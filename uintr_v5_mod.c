// SPDX-License-Identifier: GPL-2.0
/*
 * Intel UINTR IPC 内核模块 v5
 *
 * 不修改 IDT。使用系统已有的 APIC 定时器中断向量作为通知向量。
 * 定时器 handler 已包含 EOI，UINTR 硬件在 handler 运行前完成通知处理。
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/smp.h>
#include <linux/slab.h>
#include <linux/miscdevice.h>
#include <linux/fs.h>
#include <linux/uaccess.h>
#include <asm/msr.h>
#include <asm/io.h>

#include "uintr_ipc.h"

#define MSR_UINTR_RR          0x985
#define MSR_UINTR_HANDLER     0x986
#define MSR_UINTR_STACKADJUST 0x987
#define MSR_UINTR_MISC        0x988
#define MSR_UINTR_PD          0x989
#define MSR_UINTR_TT          0x98A
#define CR4_UINTR_BIT         25

/* x2APIC LVT Timer register (读取当前定时器向量) */
#define MSR_X2APIC_LVT_TIMER  0x832

static int uinv;   /* 运行时从 APIC 读取 */

/* ── per-CPU 资源 ─────────────────────────────────────────────────────────── */
struct uintr_cpu_state {
	void        *upid;
	phys_addr_t  upid_phys;
	void        *uitt;
	phys_addr_t  uitt_phys;
};
static struct uintr_cpu_state cpu_state[NR_CPUS];

/* UPID: 64 字节对齐 */
struct uintr_upid {
	u8  status;
	u8  nv;
	u8  rsvd1[2];
	u32 ndst;
	u64 pir;
	u8  rsvd2[48];
} __packed __aligned(64);

/* UITT entry: 16 字节 */
struct uintr_uitte {
	u64 low;
	u64 upid_addr;
} __packed;

static u32 current_x2apic_id(void)
{
	u32 a, b, c, d;
	cpuid_count(0x0b, 0, &a, &b, &c, &d);
	return d;
}

static bool cpu_has_uintr(void)
{
	u32 a, b, c, d;
	cpuid_count(7, 0, &a, &b, &c, &d);
	return !!(d & (1u << 5));
}

/* ── CR4.UINTR ────────────────────────────────────────────────────────────── */
static void enable_cr4_uintr(void *info)
{
	unsigned long cr4;
	u32 a, b, c, d;
	cpuid_count(7, 0, &a, &b, &c, &d);
	if (!(d & (1u << 5))) return;
	asm volatile("mov %%cr4, %0" : "=r"(cr4));
	cr4 |= (1UL << CR4_UINTR_BIT);
	asm volatile("mov %0, %%cr4" :: "r"(cr4) : "memory");
}

static void disable_cr4_uintr(void *info)
{
	unsigned long cr4;
	u32 a, b, c, d;
	cpuid_count(7, 0, &a, &b, &c, &d);
	if (!(d & (1u << 5))) return;
	wrmsrl(MSR_UINTR_RR, 0);
	wrmsrl(MSR_UINTR_HANDLER, 0);
	wrmsrl(MSR_UINTR_STACKADJUST, 0);
	wrmsrl(MSR_UINTR_MISC, 0);
	wrmsrl(MSR_UINTR_PD, 0);
	wrmsrl(MSR_UINTR_TT, 0);
	asm volatile("mov %%cr4, %0" : "=r"(cr4));
	cr4 &= ~(1UL << CR4_UINTR_BIT);
	asm volatile("mov %0, %%cr4" :: "r"(cr4) : "memory");
}

/* ── ioctl ────────────────────────────────────────────────────────────────── */
static long ioctl_register(unsigned long arg)
{
	struct uintr_register_args karg;
	struct uintr_upid *upid;
	int cpu;

	if (copy_from_user(&karg, (void __user *)arg, sizeof(karg)))
		return -EFAULT;

	cpu = get_cpu();

	if (cpu_state[cpu].upid)
		kfree(cpu_state[cpu].upid);

	upid = kzalloc(sizeof(*upid), GFP_KERNEL);
	if (!upid) { put_cpu(); return -ENOMEM; }

	upid->nv   = (u8)uinv;
	upid->ndst = current_x2apic_id();

	cpu_state[cpu].upid      = upid;
	cpu_state[cpu].upid_phys = virt_to_phys(upid);

	wrmsrl(MSR_UINTR_HANDLER, karg.handler);
	wrmsrl(MSR_UINTR_STACKADJUST, 128);
	wrmsrl(MSR_UINTR_PD, cpu_state[cpu].upid_phys);
	wrmsrl(MSR_UINTR_MISC, (u64)uinv);
	wrmsrl(MSR_UINTR_RR, 0);

	pr_info("uintr_v5: CPU %d registered — handler=0x%llx UPID@0x%llx APIC=%u UINV=0x%x\n",
		cpu, karg.handler, (u64)cpu_state[cpu].upid_phys, upid->ndst, uinv);

	karg.upid_phys = cpu_state[cpu].upid_phys;
	put_cpu();

	if (copy_to_user((void __user *)arg, &karg, sizeof(karg)))
		return -EFAULT;
	return 0;
}

static long ioctl_connect(unsigned long arg)
{
	struct uintr_connect_args karg;
	struct uintr_uitte *uitt;
	int cpu;
	u64 misc;

	if (copy_from_user(&karg, (void __user *)arg, sizeof(karg)))
		return -EFAULT;

	cpu = get_cpu();

	if (cpu_state[cpu].uitt)
		kfree(cpu_state[cpu].uitt);

	uitt = kzalloc(sizeof(*uitt), GFP_KERNEL);
	if (!uitt) { put_cpu(); return -ENOMEM; }

	uitt->low       = ((u64)(karg.vector & 0x3F) << 1) | 1ULL;
	uitt->upid_addr = karg.target_upid_phys;

	cpu_state[cpu].uitt      = uitt;
	cpu_state[cpu].uitt_phys = virt_to_phys(uitt);

	wrmsrl(MSR_UINTR_TT, (cpu_state[cpu].uitt_phys & ~0xFULL) | 1ULL);

	rdmsrl(MSR_UINTR_MISC, misc);
	misc = (misc & 0xFFULL) | (0ULL << 32);
	wrmsrl(MSR_UINTR_MISC, misc);

	pr_info("uintr_v5: CPU %d connected — UITT@0x%llx → target=0x%llx vec=%u\n",
		cpu, (u64)cpu_state[cpu].uitt_phys, karg.target_upid_phys, karg.vector);

	put_cpu();
	return 0;
}

static long uintr_ioctl(struct file *f, unsigned int cmd, unsigned long arg)
{
	switch (cmd) {
	case UINTR_IOCTL_REGISTER: return ioctl_register(arg);
	case UINTR_IOCTL_CONNECT:  return ioctl_connect(arg);
	default: return -EINVAL;
	}
}

static const struct file_operations uintr_fops = {
	.owner          = THIS_MODULE,
	.unlocked_ioctl = uintr_ioctl,
};

static struct miscdevice uintr_miscdev = {
	.minor = MISC_DYNAMIC_MINOR,
	.name  = "uintr_v5",
	.fops  = &uintr_fops,
};

/* ── 模块 init/exit ──────────────────────────────────────────────────────── */
static int __init uintr_v5_init(void)
{
	u64 lvtt;
	int ret;

	if (!cpu_has_uintr()) {
		pr_err("uintr_v5: UINTR not supported\n");
		return -ENODEV;
	}

	/* 读取当前 CPU 的 APIC 定时器向量 */
	rdmsrl(MSR_X2APIC_LVT_TIMER, lvtt);
	uinv = (int)(lvtt & 0xFF);
	pr_info("uintr_v5: APIC timer vector = 0x%x, using as UINV\n", uinv);

	on_each_cpu(enable_cr4_uintr, NULL, 1);
	pr_info("uintr_v5: CR4.UINTR enabled on all CPUs\n");

	ret = misc_register(&uintr_miscdev);
	if (ret) {
		pr_err("uintr_v5: misc_register failed: %d\n", ret);
		on_each_cpu(disable_cr4_uintr, NULL, 1);
		return ret;
	}

	pr_info("uintr_v5: /dev/uintr_v5 ready\n");
	return 0;
}

static void __exit uintr_v5_exit(void)
{
	int i;
	misc_deregister(&uintr_miscdev);
	on_each_cpu(disable_cr4_uintr, NULL, 1);
	for (i = 0; i < NR_CPUS; i++) {
		kfree(cpu_state[i].upid);
		kfree(cpu_state[i].uitt);
	}
	pr_info("uintr_v5: unloaded\n");
}

module_init(uintr_v5_init);
module_exit(uintr_v5_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Intel UINTR IPC (timer-vec, no IDT mod)");
