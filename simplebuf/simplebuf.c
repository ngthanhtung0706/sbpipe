// SPDX-License-Identifier: GPL-2.0
/* Lab 5 - Ex3: two devices with independent buffers */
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

#define DEVICE_NAME  "simplebuf"
#define DEVICE_COUNT 2
#define BUFFER_SIZE  128

/* class_create() chi con 1 tham so tu kernel 6.4; kernel 5.15 can THIS_MODULE */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
#define sb_class_create(name) class_create(name)
#else
#define sb_class_create(name) class_create(THIS_MODULE, name)
#endif

struct simplebuf_device {
	struct cdev cdev;
	dev_t devt;
	char buffer[BUFFER_SIZE];
	size_t data_size;
};

static struct simplebuf_device devices[DEVICE_COUNT];
static dev_t first_dev;
static struct class *sbclass;

static int simplebuf_open(struct inode *inode, struct file *filp)
{
	struct simplebuf_device *dev;

	/* tu dia chi truong cdev suy ra struct simplebuf_device chua no */
	dev = container_of(inode->i_cdev, struct simplebuf_device, cdev);
	filp->private_data = dev;
	pr_info("simplebuf: opened (minor=%u)\n", iminor(inode));
	return 0;
}

static int simplebuf_release(struct inode *inode, struct file *filp)
{
	pr_info("simplebuf: released (minor=%u)\n", iminor(inode));
	return 0;
}

static ssize_t simplebuf_read(struct file *filp, char __user *buf,
			      size_t count, loff_t *ppos)
{
	struct simplebuf_device *dev = filp->private_data;
	size_t available, not_copied, copied;

	if (count == 0)
		return 0;
	if (*ppos < 0 || *ppos > (loff_t)BUFFER_SIZE)
		return -EINVAL;
	if (*ppos >= (loff_t)dev->data_size)
		return 0;	/* EOF */

	available = dev->data_size - (size_t)*ppos;
	if (count > available)
		count = available;

	not_copied = copy_to_user(buf, dev->buffer + (size_t)*ppos, count);
	copied = count - not_copied;
	if (copied == 0)
		return -EFAULT;

	*ppos += copied;
	return copied;
}

static ssize_t simplebuf_write(struct file *filp, const char __user *buf,
			       size_t count, loff_t *ppos)
{
	struct simplebuf_device *dev = filp->private_data;
	size_t available, not_copied, copied;

	if (count == 0)
		return 0;
	if (*ppos < 0 || *ppos > (loff_t)BUFFER_SIZE)
		return -EINVAL;
	if (*ppos == (loff_t)BUFFER_SIZE)
		return -ENOSPC;

	available = BUFFER_SIZE - (size_t)*ppos;
	if (count > available)
		count = available;

	not_copied = copy_from_user(dev->buffer + (size_t)*ppos, buf, count);
	copied = count - not_copied;
	if (copied == 0)
		return -EFAULT;

	*ppos += copied;
	if (*ppos > (loff_t)dev->data_size)
		dev->data_size = (size_t)*ppos;
	return copied;
}

static loff_t simplebuf_llseek(struct file *filp, loff_t offset, int whence)
{
	struct simplebuf_device *dev = filp->private_data;
	loff_t base, new_pos;

	switch (whence) {
	case SEEK_SET:
		base = 0;
		break;
	case SEEK_CUR:
		base = filp->f_pos;
		break;
	case SEEK_END:
		base = (loff_t)dev->data_size;
		break;
	default:
		return -EINVAL;
	}

	/* kiem tra truoc khi cong de tranh tran so */
	if (offset < -base || offset > (loff_t)dev->data_size - base)
		return -EINVAL;

	new_pos = base + offset;
	filp->f_pos = new_pos;
	return new_pos;
}

static const struct file_operations simplebuf_fops = {
	.owner   = THIS_MODULE,
	.open    = simplebuf_open,
	.release = simplebuf_release,
	.read    = simplebuf_read,
	.write   = simplebuf_write,
	.llseek  = simplebuf_llseek,
};

static int __init simplebuf_init(void)
{
	struct device *d;
	int ret, i;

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

		/* moi thiet bi co cdev rieng, dung chung simplebuf_fops */
		cdev_init(&devices[i].cdev, &simplebuf_fops);
		devices[i].cdev.owner = THIS_MODULE;
		ret = cdev_add(&devices[i].cdev, devices[i].devt, 1);
		if (ret < 0)
			goto err_devices;

		d = device_create(sbclass, NULL, devices[i].devt, NULL,
				  "simplebuf%d", i);
		if (IS_ERR(d)) {
			ret = PTR_ERR(d);
			cdev_del(&devices[i].cdev);
			goto err_devices;
		}
		pr_info("simplebuf: registered simplebuf%d (major=%u, minor=%u)\n",
			i, MAJOR(devices[i].devt), MINOR(devices[i].devt));
	}
	return 0;

err_devices:
	while (--i >= 0) {	/* chi huy nhung thiet bi da tao xong */
		device_destroy(sbclass, devices[i].devt);
		cdev_del(&devices[i].cdev);
	}
	class_destroy(sbclass);
err_region:
	unregister_chrdev_region(first_dev, DEVICE_COUNT);
	return ret;
}

static void __exit simplebuf_exit(void)
{
	int i;

	for (i = DEVICE_COUNT - 1; i >= 0; i--) {
		device_destroy(sbclass, devices[i].devt);
		cdev_del(&devices[i].cdev);
	}
	class_destroy(sbclass);
	unregister_chrdev_region(first_dev, DEVICE_COUNT);
	pr_info("simplebuf: unregistered\n");
}

module_init(simplebuf_init);
module_exit(simplebuf_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Student");
MODULE_DESCRIPTION("Lab 5 - Ex3: two devices with independent buffers");
