// SPDX-License-Identifier: GPL-2.0
/*
 * ashmem ioctl compatibility for shmem-backed memfds.
 *
 * Android's libcutils uses memfd instead of /dev/ashmem when the kernel
 * answers the ashmem ioctls on a memfd. This is a C port of
 * ashmem_memfd_ioctl_inner() from the Android Common Kernel
 * (android16-6.12, drivers/staging/android/ashmem.rs), which Google
 * wrote in Rust against a full ashmem driver.
 *
 * Copyright 2008 Google Inc. (ashmem UAPI)
 * Copyright (C) 2024 Google LLC (original Rust implementation)
 */

#include <linux/compat.h>
#include <linux/dcache.h>
#include <linux/fcntl.h>
#include <linux/fs.h>
#include <linux/ioctl.h>
#include <linux/memfd.h>
#include <linux/mman.h>
#include <linux/shmem_fs.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <uapi/linux/ashmem.h>

#include "internal.h"

#ifdef CONFIG_COMPAT
/* 32-bit userspace on 64-bit kernels */
enum {
	COMPAT_ASHMEM_SET_SIZE		= _IOW(__ASHMEMIOC, 3, compat_size_t),
	COMPAT_ASHMEM_SET_PROT_MASK	= _IOW(__ASHMEMIOC, 5, unsigned int),
	COMPAT_ASHMEM_GET_FILE_ID	= _IOR(__ASHMEMIOC, 11, compat_uptr_t),
};
#endif

#define WRITE_SEALS_MASK	(F_SEAL_WRITE | F_SEAL_FUTURE_WRITE)

static long ashmem_memfd_get_name(struct file *file, unsigned long arg)
{
	struct name_snapshot snap;
	char name[ASHMEM_NAME_LEN] = {};
	const char *n;
	size_t len;
	long ret = 0;

	take_dentry_name_snapshot(&snap, file->f_path.dentry);
	n = snap.name.name;
	if (!strncmp(n, "memfd:", 6))
		n += 6;
	len = min_t(size_t, strlen(n), ASHMEM_NAME_LEN - 1);
	memcpy(name, n, len);
	release_dentry_name_snapshot(&snap);

	/* include the NUL terminator */
	if (copy_to_user((void __user *)arg, name, len + 1))
		ret = -EFAULT;
	return ret;
}

static long ashmem_memfd_set_prot_mask(struct file *file, unsigned long prot)
{
	long seals;

	seals = memfd_fcntl(file, F_GET_SEALS, 0);
	if (seals < 0)
		return seals;

	/* The memfd compat layer does not support unsetting these. */
	prot |= PROT_READ | PROT_EXEC;

	if ((seals & WRITE_SEALS_MASK) && (prot & PROT_WRITE))
		return -EINVAL;	/* can't add PROT bits */

	if (!(seals & WRITE_SEALS_MASK) && !(prot & PROT_WRITE))
		return memfd_fcntl(file, F_ADD_SEALS, F_SEAL_FUTURE_WRITE);

	return 0;
}

long ashmem_memfd_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	struct inode *inode = file_inode(file);
	unsigned long ino = inode->i_ino;
	long seals;

#ifdef CONFIG_COMPAT
	switch (cmd) {
	case COMPAT_ASHMEM_SET_SIZE:
		cmd = ASHMEM_SET_SIZE;
		break;
	case COMPAT_ASHMEM_SET_PROT_MASK:
		cmd = ASHMEM_SET_PROT_MASK;
		break;
	case COMPAT_ASHMEM_GET_FILE_ID:
		if (put_user((u32)ino, (u32 __user *)compat_ptr(arg)))
			return -EFAULT;
		return 0;
	}
#endif

	switch (cmd) {
	case ASHMEM_GET_NAME:
		return ashmem_memfd_get_name(file, arg);
	case ASHMEM_GET_SIZE:
		return i_size_read(inode);
	case ASHMEM_SET_PROT_MASK:
		return ashmem_memfd_set_prot_mask(file, arg);
	case ASHMEM_GET_PROT_MASK:
		seals = memfd_fcntl(file, F_GET_SEALS, 0);
		if (seals < 0)
			return seals;
		return PROT_READ | PROT_EXEC |
		       ((seals & WRITE_SEALS_MASK) ? 0 : PROT_WRITE);
	case ASHMEM_GET_FILE_ID:
		if (put_user(ino, (unsigned long __user *)arg))
			return -EFAULT;
		return 0;
	/* Pinning is a no-op: memfd pages are never purged. */
	case ASHMEM_PIN:
		return ASHMEM_NOT_PURGED;
	case ASHMEM_UNPIN:
		return 0;
	case ASHMEM_GET_PIN_STATUS:
		return ASHMEM_IS_PINNED;
	case ASHMEM_PURGE_ALL_CACHES:
		return capable(CAP_SYS_ADMIN) ? 0 : -EPERM;
	/*
	 * SET_NAME/SET_SIZE are never needed: libcutils sets name and size
	 * when it creates the fd and knows whether it is ashmem or memfd.
	 */
	case ASHMEM_SET_NAME:
	case ASHMEM_SET_SIZE:
		return -EINVAL;
	}
	return -ENOTTY;
}
