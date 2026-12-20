/* SPDX-License-Identifier: MIT */
/*
 * Shared UAPI definitions between the chardev_demo kernel module and the
 * userspace test program. Keep this header free of kernel-internal headers
 * so that the same file can be included from both sides.
 */
#ifndef CHARDEV_UAPI_H
#define CHARDEV_UAPI_H

#ifdef __KERNEL__
#include <linux/ioctl.h>
#include <linux/types.h>
#else
#include <sys/ioctl.h>
#include <linux/types.h>
#endif

#define CHARDEV_DEV_NAME "chardev_demo"
#define CHARDEV_BUF_SIZE 4096

struct chardev_stats {
	__u32 open_count;     /* file descriptors currently open            */
	__u32 open_calls;     /* open() calls since the module was loaded   */
	__u32 read_calls;
	__u32 write_calls;
	__u32 ioctl_calls;
	__u64 bytes_read;
	__u64 bytes_written;
	__u32 buf_len;        /* valid bytes currently stored in the buffer */
	__u32 buf_size;       /* buffer capacity                            */
};

#define CHARDEV_IOC_MAGIC 'k'

/* Get the number of valid bytes in the kernel buffer. arg: __u32 __user * */
#define CHARDEV_IOC_GET_LEN \
	_IOR(CHARDEV_IOC_MAGIC, 1, __u32)

/* Zero-fill the buffer and set its length to 0. arg: none */
#define CHARDEV_IOC_RESET \
	_IO(CHARDEV_IOC_MAGIC, 2)

/* Copy a struct chardev_stats snapshot to userspace. arg: struct chardev_stats __user * */
#define CHARDEV_IOC_GET_STATS \
	_IOR(CHARDEV_IOC_MAGIC, 3, struct chardev_stats)

#endif /* CHARDEV_UAPI_H */
