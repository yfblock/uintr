// SPDX-License-Identifier: GPL-2.0
/*
 * Intel UINTR 完整 IPC 测试内核模块
 *
 * 功能:
 *  1. 启用 CR4.UINTR
 *  2. 在 IDT 中安装通知向量 handler (仅做 EOI + IRET)
 *  3. 提供 /dev/uintr_test 字符设备，通过 ioctl 为用户态配置:
 *     - REGISTER: 分配 UPID，写入 HANDLER/STACKADJUST/PD/MISC MSR
 *     - CONNECT:  分配 UITT，写入 TT MSR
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
#include <asm/desc.h>
#include <asm/io.h>

#include "uintr_ipc.h"

/* ── MSR 定义 ─────────────────────────────────────────────────────────────── */
#define MSR_UINTR_RR          0x985
#define MSR_UINTR_HANDLER     0x986
#define MSR_UINTR_STACKADJUST 0x987
#define MSR_UINTR_MISC        0x988
#define MSR_UINTR_PD          0x989
#define MSR_UINTR_TT          0x98A
#define CR4_UINTR_BIT         25

/*
 * 通知向量号 — 模块参数，可在 insmod 时指定。
 * 默认 0x40，位于设备 IRQ 范围低端，在 MSI 为主的现代系统上通常空闲。
 */
static int uinv = 0x40;
module_param(uinv, int, 0444);

/* ── 通知向量的 IDT handler ──────────────────────────────────────────────── */
/*
 * SENDUIPI 发出 IPI 后，目标 CPU 在 IDT[UINV] 上触发中断。
 * 硬件在调用此 handler 之前已完成 UPID→UINTR_RR 的转移。
 * handler 只需 EOI APIC 然后 IRET；用户中断在回到 Ring 3 后由硬件投递。
 * 使用 x2APIC MSR 0x80B (IA32_X2APIC_EOI) 做 EOI。
 */
asm(
	".pushsection .text\n"
	".globl uintr_notify_entry\n"
	".type uintr_notify_entry, @function\n"
	"uintr_notify_entry:\n"
	"    endbr64\n"
	"    push %rax\n"
	"    push %rcx\n"
	"    push %rdx\n"
	"    xor  %eax, %eax\n"
	"    xor  %edx, %edx\n"
	"    mov  $0x80b, %ecx\n"
	"    wrmsr\n"
	"    pop  %rdx\n"
	"    pop  %rcx\n"
	"    pop  %rax\n"
	"    iretq\n"
	".popsection\n"
);
extern void uintr_notify_entry(void);

/* ── IDT 操作 ─────────────────────────────────────────────────────────────── */
static gate_desc saved_idt_entry;
static bool idt_patched;

/*
 * IDT 在现代内核中被映射为只读页。
 * 通过临时清除 CR0.WP 绕过页保护来写入 IDT。
 * 仅在 cli 保护下执行，窗口极短。
 */
static void idt_write_entry(gate_desc *table, int vec, const gate_desc *g)
{
	unsigned long cr0, flags;

	local_irq_save(flags);
	asm volatile("mov %%cr0, %0" : "=r"(cr0));
	asm volatile("mov %0, %%cr0" :: "r"(cr0 & ~X86_CR0_WP) : "memory");
	memcpy(&table[vec], g, sizeof(*g));
	asm volatile("mov %0, %%cr0" :: "r"(cr0) : "memory");
	local_irq_restore(flags);
}

static void install_notification_vector(void)
{
	struct desc_ptr idt;
	gate_desc desc;
	gate_desc *table;

	store_idt(&idt);
	table = (gate_desc *)idt.address;

	saved_idt_entry = table[uinv];

	memset(&desc, 0, sizeof(desc));
	desc.offset_low    = (u16)(unsigned long)uintr_notify_entry;
	desc.segment       = __KERNEL_CS;
	desc.bits.type     = GATE_INTERRUPT;
	desc.bits.dpl      = 0;
	desc.bits.p        = 1;
	desc.offset_middle = (u16)((unsigned long)uintr_notify_entry >> 16);
	desc.offset_high   = (u32)((unsigned long)uintr_notify_entry >> 32);

	idt_write_entry(table, uinv, &desc);
	idt_patched = true;
	pr_info("uintr_test: IDT[0x%x] notification handler installed\n", uinv);
}

static void restore_notification_vector(void)
{
	struct desc_ptr idt;

	if (!idt_patched)
		return;
	store_idt(&idt);
	idt_write_entry((gate_desc *)idt.address, uinv, &saved_idt_entry);
	idt_patched = false;
}

/* ── per-CPU 资源 ─────────────────────────────────────────────────────────── */
struct uintr_cpu_state {
	void        *upid;
	phys_addr_t  upid_phys;
	void        *uitt;
	phys_addr_t  uitt_phys;
};

static struct uintr_cpu_state cpu_state[NR_CPUS];

/* UPID: 64 字节, 64 字节对齐 (命名加前缀避免与 linux/pid.h 冲突) */
struct uintr_upid {
	u8  status;    /* bit 0: ON, bit 1: SN */
	u8  nv;
	u8  rsvd1[2];
	u32 ndst;      /* x2APIC ID */
	u64 pir;
	u8  rsvd2[48];
} __packed __aligned(64);

/* UITT entry: 16 字节 */
struct uintr_uitte {
	u64 low;       /* bit 0: V, bits 7:1: UV */
	u64 upid_addr; /* 目标 UPID 物理地址 */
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

/* ── CR4.UINTR 管理 ──────────────────────────────────────────────────────── */
static void enable_cr4_uintr(void *info)
{
	unsigned long cr4;
	u32 a, b, c, d;

	cpuid_count(7, 0, &a, &b, &c, &d);
	if (!(d & (1u << 5)))
		return;
	asm volatile("mov %%cr4, %0" : "=r"(cr4));
	cr4 |= (1UL << CR4_UINTR_BIT);
	asm volatile("mov %0, %%cr4" :: "r"(cr4) : "memory");
}

static void disable_cr4_uintr(void *info)
{
	unsigned long cr4;
	u32 a, b, c, d;

	cpuid_count(7, 0, &a, &b, &c, &d);
	if (!(d & (1u << 5)))
		return;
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

/* ── ioctl 实现 ───────────────────────────────────────────────────────────── */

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

	pr_info("uintr_test: CPU %d registered — handler=0x%llx UPID@0x%llx APIC=%u\n",
		cpu, karg.handler, (u64)cpu_state[cpu].upid_phys, upid->ndst);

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

	pr_info("uintr_test: CPU %d connected — UITT@0x%llx → target_UPID=0x%llx vec=%u\n",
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
	.name  = "uintr_test",
	.fops  = &uintr_fops,
};

/* ── 模块生命周期 ─────────────────────────────────────────────────────────── */
static int __init uintr_test_init(void)
{
	int ret;

	if (!cpu_has_uintr()) {
		pr_err("uintr_test: UINTR not supported\n");
		return -ENODEV;
	}

	on_each_cpu(enable_cr4_uintr, NULL, 1);
	pr_info("uintr_test: CR4.UINTR enabled on all capable CPUs\n");

	install_notification_vector();

	ret = misc_register(&uintr_miscdev);
	if (ret) {
		pr_err("uintr_test: misc_register failed: %d\n", ret);
		restore_notification_vector();
		on_each_cpu(disable_cr4_uintr, NULL, 1);
		return ret;
	}

	pr_info("uintr_test: /dev/uintr_test ready (UINV=0x%x)\n", uinv);
	return 0;
}

static void __exit uintr_test_exit(void)
{
	int i;

	misc_deregister(&uintr_miscdev);
	restore_notification_vector();
	on_each_cpu(disable_cr4_uintr, NULL, 1);

	for (i = 0; i < NR_CPUS; i++) {
		kfree(cpu_state[i].upid);
		kfree(cpu_state[i].uitt);
	}

	pr_info("uintr_test: unloaded\n");
}

module_init(uintr_test_init);
module_exit(uintr_test_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Intel UINTR IPC test module");
