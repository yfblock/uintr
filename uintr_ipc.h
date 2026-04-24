/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef _UINTR_IPC_H
#define _UINTR_IPC_H

#include <linux/types.h>
#include <linux/ioctl.h>

#define UINTR_IOC_MAGIC 'U'

/* 注册当前线程为 UINTR 接收方：分配 UPID，配置 HANDLER/PD/MISC MSR */
struct uintr_register_args {
	__u64 handler;        /* in:  用户中断 handler 地址 */
	__u64 upid_phys;      /* out: 本线程 UPID 物理地址 */
};

/* 连接到目标接收方：分配 UITT，填入目标 UPID，配置 TT MSR */
struct uintr_connect_args {
	__u64 target_upid_phys;  /* in: 目标 UPID 物理地址 */
	__u8  vector;            /* in: 用户中断向量号 (0-63) */
};

#define UINTR_IOCTL_REGISTER  _IOWR(UINTR_IOC_MAGIC, 1, struct uintr_register_args)
#define UINTR_IOCTL_CONNECT   _IOW(UINTR_IOC_MAGIC, 2, struct uintr_connect_args)

#endif /* _UINTR_IPC_H */
