// SPDX-License-Identifier: MIT
/*
 * chardev_demo - a minimal Linux character device driver for learning
 *
 * What it does
 *   - Registers one character device (alloc_chrdev_region + cdev_add) and
 *     creates /dev/chardev_demo through class_create()/device_create(), which
 *     udev (or devtmpfs) picks up. Without udev the node can be created by
 *     hand:  mknod /dev/chardev_demo c <major> 0   (major: /proc/devices)
 *   - read()/write() operate on a single 4 KiB kernel buffer. Each open file
 *     description keeps its own file position, the buffer itself is shared.
 *   - Three ioctls: CHARDEV_IOC_GET_LEN, CHARDEV_IOC_RESET,
 *     CHARDEV_IOC_GET_STATS (see chardev_uapi.h).
 *   - One mutex serialises every access to the shared buffer and counters.
 *   - lseek() is implemented in chardev_llseek(): SEEK_END is relative to the
 *     current valid length. (default_llseek would use i_size, which is always
 *     0 on a char device, and a missing .llseek makes the kernel return ESPIPE.)
 *
 * Known limits (on purpose, this is the smallest runnable version)
 *   - One device instance, no poll/mmap, no 32-bit compat ioctl.
 *   - The module must not be unloaded while the device is open.
 */
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/fs.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/version.h>

#include "chardev_uapi.h"

#define DEV_NAME CHARDEV_DEV_NAME

static dev_t chardev_devno;
static struct cdev chardev_cdev;
static struct class *chardev_class;
static struct device *chardev_device;

static char *chardev_buf;                  /* CHARDEV_BUF_SIZE bytes          */
static DEFINE_MUTEX(chardev_lock);         /* protects buffer, len, stats     */
static size_t chardev_len;                 /* valid bytes in chardev_buf      */
static struct chardev_stats chardev_stats; /* counters, buf_* filled on demand */

static int chardev_open(struct inode *inode, struct file *filp)
{
	(void)inode;
	(void)filp;

	mutex_lock(&chardev_lock);
	chardev_stats.open_count++;
	chardev_stats.open_calls++;
	mutex_unlock(&chardev_lock);

	return 0;
}

static int chardev_release(struct inode *inode, struct file *filp)
{
	(void)inode;
	(void)filp;

	mutex_lock(&chardev_lock);
	if (chardev_stats.open_count > 0)
		chardev_stats.open_count--;
	mutex_unlock(&chardev_lock);

	return 0;
}

static ssize_t chardev_read(struct file *filp, char __user *ubuf,
			    size_t count, loff_t *ppos)
{
	ssize_t ret;
	size_t n;

	(void)filp;

	if (mutex_lock_interruptible(&chardev_lock))
		return -ERESTARTSYS;

	chardev_stats.read_calls++;

	/* Nothing left to read (also covers *ppos >= chardev_len). */
	if (*ppos < 0 || *ppos >= (loff_t)chardev_len) {
		ret = 0;
		goto out;
	}

	n = min(count, chardev_len - (size_t)*ppos);
	if (copy_to_user(ubuf, chardev_buf + *ppos, n)) {
		ret = -EFAULT;
		goto out;
	}

	*ppos += (loff_t)n;
	chardev_stats.bytes_read += n;
	ret = (ssize_t)n;

out:
	mutex_unlock(&chardev_lock);
	return ret;
}

static ssize_t chardev_write(struct file *filp, const char __user *ubuf,
			     size_t count, loff_t *ppos)
{
	ssize_t ret;
	size_t n;

	(void)filp;

	if (mutex_lock_interruptible(&chardev_lock))
		return -ERESTARTSYS;

	chardev_stats.write_calls++;

	if (*ppos < 0 || *ppos >= (loff_t)CHARDEV_BUF_SIZE) {
		ret = -ENOSPC;
		goto out;
	}

	/* Accept as much as fits; a short write tells userspace to retry. */
	n = min(count, (size_t)(CHARDEV_BUF_SIZE - *ppos));
	if (copy_from_user(chardev_buf + *ppos, ubuf, n)) {
		ret = -EFAULT;
		goto out;
	}

	*ppos += (loff_t)n;
	if (*ppos > (loff_t)chardev_len)
		chardev_len = (size_t)*ppos;
	chardev_stats.bytes_written += n;

	ret = (ssize_t)n;

out:
	mutex_unlock(&chardev_lock);
	return ret;
}

static long chardev_ioctl(struct file *filp, unsigned int cmd,
			  unsigned long arg)
{
	long ret = 0;

	(void)filp;

	if (_IOC_TYPE(cmd) != CHARDEV_IOC_MAGIC)
		return -ENOTTY;

	mutex_lock(&chardev_lock);
	chardev_stats.ioctl_calls++;

	switch (cmd) {
	case CHARDEV_IOC_GET_LEN: {
		__u32 len = (__u32)chardev_len;

		if (copy_to_user((void __user *)arg, &len, sizeof(len)))
			ret = -EFAULT;
		break;
	}
	case CHARDEV_IOC_RESET:
		memset(chardev_buf, 0, CHARDEV_BUF_SIZE);
		chardev_len = 0;
		break;
	case CHARDEV_IOC_GET_STATS: {
		struct chardev_stats snap = chardev_stats;

		snap.buf_len = (__u32)chardev_len;
		snap.buf_size = (__u32)CHARDEV_BUF_SIZE;
		if (copy_to_user((void __user *)arg, &snap, sizeof(snap)))
			ret = -EFAULT;
		break;
	}
	default:
		ret = -ENOTTY;
		break;
	}

	mutex_unlock(&chardev_lock);
	return ret;
}

static loff_t chardev_llseek(struct file *filp, loff_t offset, int whence)
{
	loff_t newpos;

	if (mutex_lock_interruptible(&chardev_lock))
		return -ERESTARTSYS;

	switch (whence) {
	case SEEK_SET:
		newpos = offset;
		break;
	case SEEK_CUR:
		newpos = filp->f_pos + offset;
		break;
	case SEEK_END:
		newpos = (loff_t)chardev_len + offset;
		break;
	default:
		mutex_unlock(&chardev_lock);
		return -EINVAL;
	}

	if (newpos < 0) {
		mutex_unlock(&chardev_lock);
		return -EINVAL;
	}

	filp->f_pos = newpos;
	mutex_unlock(&chardev_lock);
	return newpos;
}

static const struct file_operations chardev_fops = {
	.owner          = THIS_MODULE,
	.open           = chardev_open,
	.release        = chardev_release,
	.read           = chardev_read,
	.write          = chardev_write,
	.unlocked_ioctl = chardev_ioctl,
	.llseek         = chardev_llseek, /* SEEK_END = current valid length (see above) */
};

static int __init chardev_init(void)
{
	int ret;

	chardev_buf = kzalloc(CHARDEV_BUF_SIZE, GFP_KERNEL);
	if (!chardev_buf)
		return -ENOMEM;

	ret = alloc_chrdev_region(&chardev_devno, 0, 1, DEV_NAME);
	if (ret) {
		pr_err(DEV_NAME ": alloc_chrdev_region failed: %d\n", ret);
		goto err_free_buf;
	}

	cdev_init(&chardev_cdev, &chardev_fops);
	chardev_cdev.owner = THIS_MODULE;
	(void)cdev_add(&chardev_cdev, chardev_devno, 1);

	/*
	 * class_create() lost its owner argument in Linux 6.4; keep the driver
	 * building on both sides of that change.
	 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(6, 4, 0)
	chardev_class = class_create(DEV_NAME);
#else
	chardev_class = class_create(THIS_MODULE, DEV_NAME);
#endif
	if (IS_ERR(chardev_class)) {
		ret = PTR_ERR(chardev_class);
		pr_err(DEV_NAME ": class_create failed: %d\n", ret);
		goto err_cdev_del;
	}

	chardev_device = device_create(chardev_class, NULL, chardev_devno,
				       NULL, DEV_NAME);
	if (IS_ERR(chardev_device)) {
		ret = PTR_ERR(chardev_device);
		pr_err(DEV_NAME ": device_create failed: %d\n", ret);
		goto err_class_destroy;
	}

	pr_info(DEV_NAME ": loaded, major=%d minor=%d buf=%d bytes\n",
		MAJOR(chardev_devno), MINOR(chardev_devno), CHARDEV_BUF_SIZE);
	return 0;

err_class_destroy:
	class_destroy(chardev_class);
err_cdev_del:
	cdev_del(&chardev_cdev);
	unregister_chrdev_region(chardev_devno, 1);
err_free_buf:
	kfree(chardev_buf);
	chardev_buf = NULL;
	return ret;
}

static void __exit chardev_exit(void)
{
	device_destroy(chardev_class, chardev_devno);
	class_destroy(chardev_class);
	cdev_del(&chardev_cdev);
	unregister_chrdev_region(chardev_devno, 1);
	kfree(chardev_buf);
	chardev_buf = NULL;
	pr_info(DEV_NAME ": unloaded\n");
}

module_init(chardev_init);
module_exit(chardev_exit);

MODULE_LICENSE("Dual MIT/GPL");
MODULE_AUTHOR("Necik901");
MODULE_DESCRIPTION("Minimal character device: 4 KiB shared buffer, read/write + 3 ioctls");
