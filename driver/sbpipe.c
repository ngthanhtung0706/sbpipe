// SPDX-License-Identifier: GPL-2.0
/*
 * sbpipe: phat trien tu simplebuf.c (Lab 5 - Ex3).
 * Hai thiet bi /dev/sbpipe0 va /dev/sbpipe1, moi thiet bi hoat dong nhu mot pipe.
 */
#include <linux/module.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/version.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/err.h>
#include <linux/uaccess.h>
#include <linux/errno.h>
#include <linux/math64.h>
#include <linux/mm.h>
#include <linux/mutex.h>
#include <linux/poll.h>
#include <linux/sched/signal.h>
#include <linux/wait.h>

#define DEVICE_NAME  "sbpipe"
#define DEVICE_COUNT 2
#define ATOMIC_SIZE  64			/* goi toi da 64 byte phai ghi tron mot lan */
#define MAX_CAPACITY (16 * 1024 * 1024)

/* class_create() chi con 1 tham so tu kernel 6.4; kernel 5.15 can THIS_MODULE */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
#define sb_class_create(name) class_create(name)
#else
#define sb_class_create(name) class_create(THIS_MODULE, name)
#endif

static unsigned int capacity = 4096;
module_param(capacity, uint, 0444);
MODULE_PARM_DESC(capacity, "Dung luong buffer cua moi thiet bi (64 den 16777216 byte)");

struct sbpipe_device {
	struct cdev cdev;
	dev_t devt;
	char *buffer;			/* ring buffer, dai capacity byte */
	u64 wpos;			/* tong so byte da ghi, chi tang */
	u64 rpos;			/* tong so byte da doc, chi tang */
	unsigned int nwriters;		/* so file dang mo de ghi */
	struct mutex lock;		/* bao ve buffer, wpos, rpos, nwriters */
	wait_queue_head_t readq;	/* tien trinh doc cho du lieu */
	wait_queue_head_t writeq;	/* tien trinh ghi cho cho trong */
};

static struct sbpipe_device devices[DEVICE_COUNT];
static dev_t first_dev;
static struct class *sbclass;

/* so byte dang co trong buffer, phai giu lock khi goi */
static u32 sb_used(struct sbpipe_device *dev)
{
	lockdep_assert_held(&dev->lock);
	return dev->wpos - dev->rpos;
}

/* so byte con trong, phai giu lock khi goi */
static u32 sb_free(struct sbpipe_device *dev)
{
	return capacity - sb_used(dev);
}

/* so byte trong buffer khong duoc vuot qua capacity */
static void sb_check(struct sbpipe_device *dev)
{
	WARN_ONCE(dev->wpos - dev->rpos > capacity,
		  "sbpipe: sai trang thai: wpos=%llu rpos=%llu capacity=%u\n",
		  dev->wpos, dev->rpos, capacity);
}

/* chep count byte tu vi tri rpos ra user, chua tang rpos */
static int sb_copy_out(struct sbpipe_device *dev, char __user *buf, u32 count)
{
	u32 off, first;

	div_u64_rem(dev->rpos, capacity, &off);
	first = min(count, capacity - off);	/* phan nam truoc cuoi buffer */
	if (copy_to_user(buf, dev->buffer + off, first) ||
	    copy_to_user(buf + first, dev->buffer, count - first))
		return -EFAULT;
	return 0;
}

/* chep count byte tu user vao vi tri wpos, chua tang wpos */
static int sb_copy_in(struct sbpipe_device *dev, const char __user *buf, u32 count)
{
	u32 off, first;

	div_u64_rem(dev->wpos, capacity, &off);
	first = min(count, capacity - off);
	if (copy_from_user(dev->buffer + off, buf, first) ||
	    copy_from_user(dev->buffer, buf + first, count - first))
		return -EFAULT;
	return 0;
}

/* Hai dieu kien cho duoi day doc khong giu lock, thuc day phai kiem tra lai. */
static bool sb_can_read(struct sbpipe_device *dev)
{
	return READ_ONCE(dev->wpos) != READ_ONCE(dev->rpos) ||
	       !READ_ONCE(dev->nwriters);
}

static bool sb_can_write(struct sbpipe_device *dev, u32 need)
{
	return READ_ONCE(dev->wpos) - READ_ONCE(dev->rpos) <= capacity - need;
}

static int sbpipe_open(struct inode *inode, struct file *filp)
{
	struct sbpipe_device *dev;

	/* tu dia chi truong cdev suy ra struct sbpipe_device chua no */
	dev = container_of(inode->i_cdev, struct sbpipe_device, cdev);
	filp->private_data = dev;

	if (filp->f_mode & FMODE_WRITE) {
		if (mutex_lock_interruptible(&dev->lock))
			return -ERESTARTSYS;
		WRITE_ONCE(dev->nwriters, dev->nwriters + 1);
		mutex_unlock(&dev->lock);
	}
	return stream_open(inode, filp);
}

static int sbpipe_release(struct inode *inode, struct file *filp)
{
	struct sbpipe_device *dev = filp->private_data;

	if (filp->f_mode & FMODE_WRITE) {
		mutex_lock(&dev->lock);
		WRITE_ONCE(dev->nwriters, dev->nwriters - 1);
		mutex_unlock(&dev->lock);
		/* neu la file ghi cuoi cung thi read() dang ngu phai tra ve 0 */
		wake_up_interruptible_poll(&dev->readq, EPOLLHUP);
	}
	return 0;
}

static ssize_t sbpipe_read(struct file *filp, char __user *buf,
			   size_t count, loff_t *ppos)
{
	struct sbpipe_device *dev = filp->private_data;
	size_t available;
	int ret;

	if (count == 0)
		return 0;
	if (mutex_lock_interruptible(&dev->lock))
		return -ERESTARTSYS;

	while (sb_used(dev) == 0) {
		ret = 0;		/* EOF */
		if (dev->nwriters == 0)
			goto out;
		ret = -EAGAIN;
		if (filp->f_flags & O_NONBLOCK)
			goto out;

		mutex_unlock(&dev->lock);	/* nha lock truoc khi ngu */
		if (wait_event_interruptible(dev->readq, sb_can_read(dev)))
			return -ERESTARTSYS;
		if (mutex_lock_interruptible(&dev->lock))
			return -ERESTARTSYS;
	}

	available = sb_used(dev);
	if (count > available)
		count = available;

	ret = sb_copy_out(dev, buf, count);
	if (ret)
		goto out;

	WRITE_ONCE(dev->rpos, dev->rpos + count);
	sb_check(dev);
	mutex_unlock(&dev->lock);

	wake_up_interruptible_poll(&dev->writeq, EPOLLOUT | EPOLLWRNORM);
	return count;
out:
	mutex_unlock(&dev->lock);
	return ret;
}

static ssize_t sbpipe_write(struct file *filp, const char __user *buf,
			    size_t count, loff_t *ppos)
{
	struct sbpipe_device *dev = filp->private_data;
	/* goi nho phai doi du cho cho ca goi, goi lon chi can 1 byte trong */
	u32 need = count <= ATOMIC_SIZE ? count : 1;
	size_t available;
	int ret;

	if (count == 0)
		return 0;
	if (mutex_lock_interruptible(&dev->lock))
		return -ERESTARTSYS;

	while (sb_free(dev) < need) {
		ret = -EAGAIN;
		if (filp->f_flags & O_NONBLOCK)
			goto out;

		mutex_unlock(&dev->lock);	/* nha lock truoc khi ngu */
		if (wait_event_interruptible(dev->writeq, sb_can_write(dev, need)))
			return -ERESTARTSYS;
		if (mutex_lock_interruptible(&dev->lock))
			return -ERESTARTSYS;
	}

	available = sb_free(dev);
	if (count > available)
		count = available;

	ret = sb_copy_in(dev, buf, count);
	if (ret)
		goto out;

	WRITE_ONCE(dev->wpos, dev->wpos + count);
	sb_check(dev);
	mutex_unlock(&dev->lock);

	wake_up_interruptible_poll(&dev->readq, EPOLLIN | EPOLLRDNORM);
	return count;
out:
	mutex_unlock(&dev->lock);
	return ret;
}

static __poll_t sbpipe_poll(struct file *filp, poll_table *wait)
{
	struct sbpipe_device *dev = filp->private_data;
	__poll_t mask = 0;

	poll_wait(filp, &dev->readq, wait);
	poll_wait(filp, &dev->writeq, wait);

	mutex_lock(&dev->lock);
	if (filp->f_mode & FMODE_READ) {
		if (sb_used(dev) > 0)
			mask |= EPOLLIN | EPOLLRDNORM;
		if (dev->nwriters == 0)
			mask |= EPOLLHUP;
	}
	if ((filp->f_mode & FMODE_WRITE) && sb_free(dev) > 0)
		mask |= EPOLLOUT | EPOLLWRNORM;
	mutex_unlock(&dev->lock);
	return mask;
}

static const struct file_operations sbpipe_fops = {
	.owner   = THIS_MODULE,
	.open    = sbpipe_open,
	.release = sbpipe_release,
	.read    = sbpipe_read,
	.write   = sbpipe_write,
	.poll    = sbpipe_poll,
};

static int __init sbpipe_init(void)
{
	struct device *d;
	int ret, i;

	BUILD_BUG_ON(!IS_ENABLED(CONFIG_64BIT));	/* can doc u64 trong mot lan */

	if (capacity < ATOMIC_SIZE || capacity > MAX_CAPACITY) {
		pr_err("sbpipe: capacity=%u khong hop le\n", capacity);
		return -EINVAL;
	}

	ret = alloc_chrdev_region(&first_dev, 0, DEVICE_COUNT, DEVICE_NAME);
	if (ret < 0)
		return ret;

	sbclass = sb_class_create(DEVICE_NAME);
	if (IS_ERR(sbclass)) {
		ret = PTR_ERR(sbclass);
		goto err_region;
	}

	for (i = 0; i < DEVICE_COUNT; i++) {
		devices[i].devt = MKDEV(MAJOR(first_dev), i);
		mutex_init(&devices[i].lock);
		init_waitqueue_head(&devices[i].readq);
		init_waitqueue_head(&devices[i].writeq);
		devices[i].buffer = kvzalloc(capacity, GFP_KERNEL);
		if (!devices[i].buffer) {
			ret = -ENOMEM;
			goto err_devices;
		}

		/* moi thiet bi co cdev rieng, dung chung sbpipe_fops */
		cdev_init(&devices[i].cdev, &sbpipe_fops);
		devices[i].cdev.owner = THIS_MODULE;
		ret = cdev_add(&devices[i].cdev, devices[i].devt, 1);
		if (ret < 0) {
			kvfree(devices[i].buffer);
			goto err_devices;
		}

		d = device_create(sbclass, NULL, devices[i].devt, NULL,
				  "sbpipe%d", i);
		if (IS_ERR(d)) {
			ret = PTR_ERR(d);
			cdev_del(&devices[i].cdev);
			kvfree(devices[i].buffer);
			goto err_devices;
		}
		pr_info("sbpipe: registered sbpipe%d (major=%u, minor=%u, capacity=%u)\n",
			i, MAJOR(devices[i].devt), MINOR(devices[i].devt), capacity);
	}
	return 0;

err_devices:
	while (--i >= 0) {	/* chi huy nhung thiet bi da tao xong */
		device_destroy(sbclass, devices[i].devt);
		cdev_del(&devices[i].cdev);
		kvfree(devices[i].buffer);
	}
	class_destroy(sbclass);
err_region:
	unregister_chrdev_region(first_dev, DEVICE_COUNT);
	return ret;
}

static void __exit sbpipe_exit(void)
{
	int i;

	for (i = DEVICE_COUNT - 1; i >= 0; i--) {
		device_destroy(sbclass, devices[i].devt);
		cdev_del(&devices[i].cdev);
		kvfree(devices[i].buffer);
	}
	class_destroy(sbclass);
	unregister_chrdev_region(first_dev, DEVICE_COUNT);
	pr_info("sbpipe: unregistered\n");
}

module_init(sbpipe_init);
module_exit(sbpipe_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Nguyen Thanh Tung");
MODULE_DESCRIPTION("Thiet bi ky tu kieu pipe cho nhieu tien trinh doc va ghi");
