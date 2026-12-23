// SPDX-License-Identifier: GPL-2.0
/*
 * sbpipe - hai thiết bị ký tự /dev/sbpipe0, /dev/sbpipe1 hoạt động như pipe.
 *
 * Mỗi thiết bị giữ hai bộ đếm 64 bit chỉ tăng, không bao giờ quay vòng:
 *   wpos = tổng số byte đã từng ghi vào,  rpos = tổng số byte đã từng đọc ra.
 * Byte thứ p của luồng nằm ở ring[p % capacity]; số byte đang chứa = wpos - rpos.
 * Chỉ writer sửa wpos, chỉ reader sửa rpos, và luôn sửa khi đang giữ sb->lock.
 */
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/math64.h>
#include <linux/minmax.h>
#include <linux/mm.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/sched/signal.h>
#include <linux/sizes.h>
#include <linux/uaccess.h>
#include <linux/wait.h>

#define SBPIPE_NAME	"sbpipe"
#define SBPIPE_NDEV	2
#define SBPIPE_ATOMIC	64	/* write() tới cỡ này không bao giờ bị chia */
#define SBPIPE_MAX_CAP	SZ_16M

static unsigned int capacity = 4096;
module_param(capacity, uint, 0444);
MODULE_PARM_DESC(capacity, "Dung luong ring moi thiet bi, 64..16777216 byte (mac dinh 4096)");

struct sbpipe {
	struct mutex lock;		/* bảo vệ rpos, wpos, nwriters, nội dung ring */
	u64 wpos;
	u64 rpos;
	unsigned int nwriters;		/* số file đang mở có quyền ghi */
	u8 *ring;
	wait_queue_head_t readq;	/* reader chờ dữ liệu hoặc EOF */
	wait_queue_head_t writeq;	/* writer chờ chỗ trống */
	struct cdev cdev;
};

static struct sbpipe sbpipes[SBPIPE_NDEV];
static struct class *sbpipe_class;
static dev_t sbpipe_base;

/* ---- Các hàm dưới đây cần giữ sb->lock ---- */

static u32 sb_used(struct sbpipe *sb)
{
	lockdep_assert_held(&sb->lock);
	return sb->wpos - sb->rpos;
}

static u32 sb_free(struct sbpipe *sb)
{
	return capacity - sb_used(sb);
}

/* Kiểm tra bất biến sau mỗi lần đổi trạng thái; sai thì WARN làm test trượt. */
static void sb_check(struct sbpipe *sb)
{
	WARN_ONCE(sb->wpos - sb->rpos > capacity,
		  "sbpipe: bat bien sai: wpos=%llu rpos=%llu capacity=%u\n",
		  sb->wpos, sb->rpos, capacity);
}

/*
 * Chép n byte đầu tiên của luồng ra user mà chưa tiêu thụ chúng.
 * Vùng dữ liệu có thể vắt qua cuối ring nên gồm tối đa hai đoạn.
 */
static int sb_peek(struct sbpipe *sb, char __user *ubuf, u32 n)
{
	u32 off, first;

	div_u64_rem(sb->rpos, capacity, &off);
	first = min(n, capacity - off);
	if (copy_to_user(ubuf, sb->ring + off, first) ||
	    copy_to_user(ubuf + first, sb->ring, n - first))
		return -EFAULT;
	return 0;
}

/*
 * Chép n byte từ user vào vùng trống ngay sau wpos. Trước khi wpos tăng,
 * không reader nào nhìn thấy các byte này, nên lỗi giữa chừng không để lại gì.
 */
static int sb_fill(struct sbpipe *sb, const char __user *ubuf, u32 n)
{
	u32 off, first;

	div_u64_rem(sb->wpos, capacity, &off);
	first = min(n, capacity - off);
	if (copy_from_user(sb->ring + off, ubuf, first) ||
	    copy_from_user(sb->ring, ubuf + first, n - first))
		return -EFAULT;
	return 0;
}

/* ---- Điều kiện chờ: đọc KHÔNG giữ lock, chỉ là gợi ý, luôn kiểm tra lại ---- */

static bool sb_may_read(struct sbpipe *sb)
{
	return READ_ONCE(sb->wpos) != READ_ONCE(sb->rpos) ||
	       !READ_ONCE(sb->nwriters);
}

static bool sb_may_write(struct sbpipe *sb, u32 need)
{
	return READ_ONCE(sb->wpos) - READ_ONCE(sb->rpos) <= capacity - need;
}

static int sb_lock(struct sbpipe *sb)
{
	return mutex_lock_interruptible(&sb->lock) ? -ERESTARTSYS : 0;
}

/* ---- file_operations ---- */

static int sbpipe_open(struct inode *inode, struct file *filp)
{
	struct sbpipe *sb = container_of(inode->i_cdev, struct sbpipe, cdev);
	int ret;

	if (filp->f_mode & FMODE_WRITE) {
		ret = sb_lock(sb);
		if (ret)
			return ret;
		WRITE_ONCE(sb->nwriters, sb->nwriters + 1);
		mutex_unlock(&sb->lock);
	}
	filp->private_data = sb;
	return stream_open(inode, filp);
}

static int sbpipe_release(struct inode *inode, struct file *filp)
{
	struct sbpipe *sb = filp->private_data;

	if (filp->f_mode & FMODE_WRITE) {
		mutex_lock(&sb->lock);
		WRITE_ONCE(sb->nwriters, sb->nwriters - 1);
		mutex_unlock(&sb->lock);
		/* Writer cuối cùng rời đi: reader đang ngủ phải dậy để nhận EOF. */
		wake_up_interruptible_poll(&sb->readq, EPOLLHUP);
	}
	return 0;
}

static ssize_t sbpipe_read(struct file *filp, char __user *ubuf,
			   size_t len, loff_t *ppos)
{
	struct sbpipe *sb = filp->private_data;
	ssize_t ret;
	u32 n;

	if (!len)
		return 0;

	ret = sb_lock(sb);
	if (ret)
		return ret;

	while (!sb_used(sb)) {
		ret = 0;
		if (!sb->nwriters)
			goto out;
		ret = -EAGAIN;
		if (filp->f_flags & O_NONBLOCK)
			goto out;

		mutex_unlock(&sb->lock);
		if (wait_event_interruptible(sb->readq, sb_may_read(sb)))
			return -ERESTARTSYS;
		ret = sb_lock(sb);
		if (ret)
			return ret;
	}

	n = min_t(size_t, len, sb_used(sb));
	ret = sb_peek(sb, ubuf, n);
	if (ret)
		goto out;

	WRITE_ONCE(sb->rpos, sb->rpos + n);
	sb_check(sb);
	mutex_unlock(&sb->lock);

	wake_up_interruptible_poll(&sb->writeq, EPOLLOUT | EPOLLWRNORM);
	return n;
out:
	mutex_unlock(&sb->lock);
	return ret;
}

static ssize_t sbpipe_write(struct file *filp, const char __user *ubuf,
			    size_t len, loff_t *ppos)
{
	struct sbpipe *sb = filp->private_data;
	/* Ghi nhỏ cần đủ chỗ cho cả gói; ghi lớn chỉ cần một byte trống. */
	u32 need = len <= SBPIPE_ATOMIC ? len : 1;
	ssize_t ret;
	u32 n;

	if (!len)
		return 0;

	ret = sb_lock(sb);
	if (ret)
		return ret;

	while (sb_free(sb) < need) {
		ret = -EAGAIN;
		if (filp->f_flags & O_NONBLOCK)
			goto out;

		mutex_unlock(&sb->lock);
		if (wait_event_interruptible(sb->writeq, sb_may_write(sb, need)))
			return -ERESTARTSYS;
		ret = sb_lock(sb);
		if (ret)
			return ret;
	}

	n = min_t(size_t, len, sb_free(sb));
	ret = sb_fill(sb, ubuf, n);
	if (ret)
		goto out;

	WRITE_ONCE(sb->wpos, sb->wpos + n);
	sb_check(sb);
	mutex_unlock(&sb->lock);

	wake_up_interruptible_poll(&sb->readq, EPOLLIN | EPOLLRDNORM);
	return n;
out:
	mutex_unlock(&sb->lock);
	return ret;
}

static __poll_t sbpipe_poll(struct file *filp, poll_table *pt)
{
	struct sbpipe *sb = filp->private_data;
	__poll_t mask = 0;

	/* Đăng ký vào cả hai hàng đợi TRƯỚC khi đọc trạng thái. */
	poll_wait(filp, &sb->readq, pt);
	poll_wait(filp, &sb->writeq, pt);

	mutex_lock(&sb->lock);
	if (filp->f_mode & FMODE_READ) {
		if (sb_used(sb))
			mask |= EPOLLIN | EPOLLRDNORM;
		if (!sb->nwriters)
			mask |= EPOLLHUP;
	}
	if ((filp->f_mode & FMODE_WRITE) && sb_free(sb))
		mask |= EPOLLOUT | EPOLLWRNORM;
	mutex_unlock(&sb->lock);
	return mask;
}

static const struct file_operations sbpipe_fops = {
	.owner		= THIS_MODULE,	/* file còn mở thì rmmod bị từ chối */
	.open		= sbpipe_open,
	.release	= sbpipe_release,
	.read		= sbpipe_read,
	.write		= sbpipe_write,
	.poll		= sbpipe_poll,
};

/* ---- Nạp và gỡ ---- */

static void sbpipe_del_one(int i)
{
	device_destroy(sbpipe_class, sbpipe_base + i);
	cdev_del(&sbpipes[i].cdev);
	kvfree(sbpipes[i].ring);
	mutex_destroy(&sbpipes[i].lock);
}

static int sbpipe_add_one(int i)
{
	struct sbpipe *sb = &sbpipes[i];
	struct device *dev;
	int ret;

	sb->ring = kvzalloc(capacity, GFP_KERNEL);
	if (!sb->ring)
		return -ENOMEM;
	mutex_init(&sb->lock);
	init_waitqueue_head(&sb->readq);
	init_waitqueue_head(&sb->writeq);

	/* Từ sau cdev_add() thiết bị có thể bị mở ngay, nên khởi tạo xong hết mới gọi. */
	cdev_init(&sb->cdev, &sbpipe_fops);
	sb->cdev.owner = THIS_MODULE;
	ret = cdev_add(&sb->cdev, sbpipe_base + i, 1);
	if (ret) {
		kobject_put(&sb->cdev.kobj);
		goto err_ring;
	}
	dev = device_create(sbpipe_class, NULL, sbpipe_base + i, NULL,
			    SBPIPE_NAME "%d", i);
	if (IS_ERR(dev)) {
		ret = PTR_ERR(dev);
		goto err_cdev;
	}
	return 0;

err_cdev:
	cdev_del(&sb->cdev);
err_ring:
	kvfree(sb->ring);
	mutex_destroy(&sb->lock);
	return ret;
}

static int __init sbpipe_init(void)
{
	int i, ret;

	BUILD_BUG_ON(!IS_ENABLED(CONFIG_64BIT)); /* READ_ONCE(u64) phải nguyên tử */

	/* Ring nhỏ hơn 64 byte không thể giữ lời hứa ghi nguyên tử 64 byte. */
	if (capacity < SBPIPE_ATOMIC || capacity > SBPIPE_MAX_CAP) {
		pr_err("sbpipe: capacity=%u ngoai khoang [%d, %d]\n",
		       capacity, SBPIPE_ATOMIC, SBPIPE_MAX_CAP);
		return -EINVAL;
	}

	ret = alloc_chrdev_region(&sbpipe_base, 0, SBPIPE_NDEV, SBPIPE_NAME);
	if (ret)
		return ret;
	sbpipe_class = class_create(SBPIPE_NAME);
	if (IS_ERR(sbpipe_class)) {
		ret = PTR_ERR(sbpipe_class);
		goto err_region;
	}
	for (i = 0; i < SBPIPE_NDEV; i++) {
		ret = sbpipe_add_one(i);
		if (ret)
			goto err_devs;
	}
	pr_info("sbpipe: nap xong, major=%d capacity=%u\n",
		MAJOR(sbpipe_base), capacity);
	return 0;

err_devs:
	while (--i >= 0)
		sbpipe_del_one(i);
	class_destroy(sbpipe_class);
err_region:
	unregister_chrdev_region(sbpipe_base, SBPIPE_NDEV);
	return ret;
}

static void __exit sbpipe_exit(void)
{
	int i;

	for (i = SBPIPE_NDEV - 1; i >= 0; i--)
		sbpipe_del_one(i);
	class_destroy(sbpipe_class);
	unregister_chrdev_region(sbpipe_base, SBPIPE_NDEV);
	pr_info("sbpipe: da go\n");
}

module_init(sbpipe_init);
module_exit(sbpipe_exit);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Thiet bi ky tu kieu pipe, nhieu reader va nhieu writer");
