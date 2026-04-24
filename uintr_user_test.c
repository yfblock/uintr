/*
 * 用户态 UINTR 指令测试程序
 *
 * ============================================================================
 *  功能说明
 * ============================================================================
 *
 * 本程序在用户态 (Ring 3) 测试三条 UINTR 指令:
 *   - TESTUI: 读取 UIF (User Interrupt Flag) 状态
 *   - CLUI:   清除 UIF，屏蔽用户态中断
 *   - STUI:   设置 UIF，允许用户态中断
 *
 * 前置条件:
 *   必须先加载 uintr_test_mod.ko 内核模块，使 CR4.UINTR (bit 25) = 1。
 *   否则执行 UINTR 指令会触发 #UD (Undefined Opcode)，
 *   在用户态表现为 SIGILL 信号。
 *
 * ============================================================================
 *  UINTR 指令编码 (用 .byte 直接写机器码)
 * ============================================================================
 *
 *   TESTUI = F3 0F 01 ED
 *     - 将 UIF 复制到 RFLAGS.CF
 *     - 用 setc 指令把 CF 存入 C 变量: CF=1 → UIF=1, CF=0 → UIF=0
 *
 *   CLUI   = F3 0F 01 EE
 *     - 原子地将 UIF 清零 (屏蔽用户中断)
 *     - 类似于 CLI 之于 IF，但 CLUI 不需要特权级
 *
 *   STUI   = F3 0F 01 EF
 *     - 原子地将 UIF 置 1 (启用用户中断)
 *     - 若有挂起的中断且 UINTR_HANDLER 已配置，会立即投递
 *
 *   为何用 .byte？
 *     当前 GCC/Binutils 版本可能尚未支持这些助记符，
 *     直接编码机器字节保证兼容性。
 *
 * ============================================================================
 *  安全机制: SIGILL 捕获
 * ============================================================================
 *
 * 若 CR4.UINTR=0，UINTR 指令会产生 #UD 异常 → 内核投递 SIGILL 到进程。
 * 本程序通过 sigsetjmp/siglongjmp + SIGILL handler 优雅处理:
 *   - 若指令正常执行 → 报告 PASS
 *   - 若触发 SIGILL   → 报告 FAIL 并提示加载内核模块
 */

#include <stdio.h>
#include <stdlib.h>
#include <signal.h>
#include <setjmp.h>

static sigjmp_buf jmp_env;
static volatile int got_sigill;

/* SIGILL 信号处理: 捕获 #UD 异常后跳回测试主流程 */
static void sigill_handler(int sig)
{
	got_sigill = 1;
	siglongjmp(jmp_env, 1);
}

/*
 * TESTUI — 测试 UIF 状态
 *
 * 机器码: F3 0F 01 ED
 * 功能:   RFLAGS.CF ← UIF
 * 返回:   1 = 用户中断已启用, 0 = 用户中断已屏蔽
 */
static inline int testui(void)
{
	unsigned char uif;
	asm volatile(".byte 0xf3,0x0f,0x01,0xed\n\t"   /* TESTUI */
		     "setc %0"                          /* CF → uif */
		     : "=r"(uif) :: "cc");
	return uif;
}

/*
 * CLUI — 清除 UIF (屏蔽用户中断)
 *
 * 机器码: F3 0F 01 EE
 * 功能:   UIF ← 0
 * 效果:   后续的用户中断将被挂起在 UINTR_RR 中，不会立即投递
 */
static inline void clui(void)
{
	asm volatile(".byte 0xf3,0x0f,0x01,0xee" ::: "cc");   /* CLUI */
}

/*
 * STUI — 设置 UIF (启用用户中断)
 *
 * 机器码: F3 0F 01 EF
 * 功能:   UIF ← 1
 * 效果:   若 UINTR_RR 中有挂起的中断请求，将立即触发投递
 */
static inline void stui(void)
{
	asm volatile(".byte 0xf3,0x0f,0x01,0xef" ::: "cc");   /* STUI */
}

int main(void)
{
	int uif, pass = 0, fail = 0;
	struct sigaction sa = { .sa_handler = sigill_handler };

	printf("==========================================\n");
	printf(" User-space UINTR Instruction Test\n");
	printf("==========================================\n\n");

	/* 注册 SIGILL 处理，以便在 CR4.UINTR=0 时优雅报错 */
	sigemptyset(&sa.sa_mask);
	sigaction(SIGILL, &sa, NULL);

	/*
	 * 测试 1: TESTUI 是否可执行
	 * 这是最基本的检查 — 如果此指令就 #UD，说明 CR4.UINTR 未启用
	 */
	got_sigill = 0;
	if (sigsetjmp(jmp_env, 1) == 0) {
		uif = testui();
		pass++;
		printf("[PASS] TESTUI executed, initial UIF = %d\n", uif);
	} else {
		fail++;
		printf("[FAIL] TESTUI caused SIGILL — CR4.UINTR not enabled?\n");
		printf("       Load uintr_test_mod.ko first.\n");
		printf("\nResults: %d passed, %d failed\n", pass, fail);
		return 1;
	}

	/*
	 * 测试 2: CLUI 将 UIF 清零
	 * 执行 CLUI 后，TESTUI 应返回 0
	 */
	got_sigill = 0;
	if (sigsetjmp(jmp_env, 1) == 0) {
		clui();
		uif = testui();
		if (uif == 0) {
			pass++;
			printf("[PASS] CLUI -> UIF = %d (expected 0)\n", uif);
		} else {
			fail++;
			printf("[FAIL] CLUI -> UIF = %d (expected 0)\n", uif);
		}
	} else {
		fail++;
		printf("[FAIL] CLUI caused SIGILL\n");
	}

	/*
	 * 测试 3: STUI 将 UIF 置 1
	 * 执行 STUI 后，TESTUI 应返回 1
	 */
	got_sigill = 0;
	if (sigsetjmp(jmp_env, 1) == 0) {
		stui();
		uif = testui();
		if (uif == 1) {
			pass++;
			printf("[PASS] STUI -> UIF = %d (expected 1)\n", uif);
		} else {
			fail++;
			printf("[FAIL] STUI -> UIF = %d (expected 1)\n", uif);
		}
	} else {
		fail++;
		printf("[FAIL] STUI caused SIGILL\n");
	}

	/*
	 * 测试 4: 多次切换一致性
	 * 反复 STUI/CLUI 各两次，验证 UIF 每次都正确翻转。
	 * 这排除了"只能设置一次"等潜在硬件异常。
	 */
	got_sigill = 0;
	if (sigsetjmp(jmp_env, 1) == 0) {
		int ok = 1;

		stui();
		if (testui() != 1) ok = 0;   /* 期望 UIF=1 */
		clui();
		if (testui() != 0) ok = 0;   /* 期望 UIF=0 */
		stui();
		if (testui() != 1) ok = 0;   /* 期望 UIF=1 */
		clui();
		if (testui() != 0) ok = 0;   /* 期望 UIF=0 */

		if (ok) {
			pass++;
			printf("[PASS] Toggle STUI/CLUI x2 correct\n");
		} else {
			fail++;
			printf("[FAIL] Toggle STUI/CLUI mismatch\n");
		}
	} else {
		fail++;
		printf("[FAIL] Toggle test caused SIGILL\n");
	}

	printf("\n==========================================\n");
	printf(" Results: %d passed, %d failed\n", pass, fail);
	printf("==========================================\n");
	return fail ? 1 : 0;
}
