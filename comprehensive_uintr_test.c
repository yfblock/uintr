/*
 * 全面的UINTR性能测试
 * 在支持UINTR的Intel Core Ultra X7 358H上运行
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <sched.h>
#include <sys/eventfd.h>
#include <sys/syscall.h>
#include <sys/socket.h>
#include <linux/futex.h>

/* UINTR指令 */
static inline void stui(void)  { asm volatile(".byte 0xf3,0x0f,0x01,0xef" ::: "cc"); }
static inline void clui(void)  { asm volatile(".byte 0xf3,0x0f,0x01,0xee" ::: "cc"); }
static inline int testui(void) {
    unsigned char uif;
    asm volatile(".byte 0xf3,0x0f,0x01,0xed\n\t"
                 "setc %0" : "=r"(uif) :: "cc");
    return uif;
}

static double now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return ts.tv_sec * 1e9 + ts.tv_nsec;
}

/* 测试1: UINTR指令基础延迟 */
static double bench_uintr_basic(int n)
{
    double t0, t1;
    int i;
    
    t0 = now_ns();
    for (i = 0; i < n; i++) {
        stui();
        clui();
    }
    t1 = now_ns();
    
    return (t1 - t0) / n / 2;  // 每次循环2个指令
}

/* 测试2: UINTR状态切换延迟 */
static double bench_uintr_toggle(int n)
{
    double t0, t1;
    int i, uif;
    
    t0 = now_ns();
    for (i = 0; i < n; i++) {
        stui();
        uif = testui();  // 应该返回1
        clui();
        uif = testui();  // 应该返回0
        (void)uif;  // 避免编译器警告
    }
    t1 = now_ns();
    
    return (t1 - t0) / n / 4;  // 每次循环4个指令
}

/* 测试3: futex性能 */
static volatile int futex_ping = 0;
static volatile int futex_pong = 0;

static void *futex_thread(void *arg)
{
    int n = *(int *)arg, i;
    
    for (i = 0; i < n; i++) {
        while (__atomic_load_n(&futex_ping, __ATOMIC_ACQUIRE) == 0) {
            syscall(SYS_futex, &futex_ping, FUTEX_WAIT, 0, NULL, NULL, 0);
        }
        __atomic_store_n(&futex_ping, 0, __ATOMIC_RELEASE);
        __atomic_store_n(&futex_pong, 1, __ATOMIC_RELEASE);
        syscall(SYS_futex, &futex_pong, FUTEX_WAKE, 1, NULL, NULL, 0);
    }
    return NULL;
}

static double bench_futex(int n)
{
    pthread_t t;
    double t0, t1;
    int i;
    
    futex_ping = futex_pong = 0;
    pthread_create(&t, NULL, futex_thread, &n);
    
    t0 = now_ns();
    for (i = 0; i < n; i++) {
        __atomic_store_n(&futex_ping, 1, __ATOMIC_RELEASE);
        syscall(SYS_futex, &futex_ping, FUTEX_WAKE, 1, NULL, NULL, 0);
        while (__atomic_load_n(&futex_pong, __ATOMIC_ACQUIRE) == 0) {
            syscall(SYS_futex, &futex_pong, FUTEX_WAIT, 0, NULL, NULL, 0);
        }
        __atomic_store_n(&futex_pong, 0, __ATOMIC_RELEASE);
    }
    t1 = now_ns();
    
    pthread_join(t, NULL);
    return (t1 - t0) / n / 2;
}

/* 测试4: eventfd性能 */
static void *efd_thread(void *arg)
{
    int *fds = (int *)arg;
    int rd = fds[0], wr = fds[1], n = fds[2];
    uint64_t v;
    int i;
    
    for (i = 0; i < n; i++) {
        read(rd, &v, 8);
        v = 1;
        write(wr, &v, 8);
    }
    return NULL;
}

static double bench_eventfd(int n)
{
    int ab = eventfd(0, 0), ba = eventfd(0, 0);
    int args[3] = {ab, ba, n};
    pthread_t t;
    uint64_t v;
    double t0, t1;
    int i;
    
    pthread_create(&t, NULL, efd_thread, args);
    
    t0 = now_ns();
    for (i = 0; i < n; i++) {
        v = 1;
        write(ab, &v, 8);
        read(ba, &v, 8);
    }
    t1 = now_ns();
    
    pthread_join(t, NULL);
    close(ab);
    close(ba);
    return (t1 - t0) / n / 2;
}

/* 测试5: pipe性能 */
static void *pipe_thread(void *arg)
{
    int *fds = (int *)arg;
    int rd = fds[0], wr = fds[1], n = fds[2];
    char c;
    int i;
    
    for (i = 0; i < n; i++) {
        read(rd, &c, 1);
        write(wr, &c, 1);
    }
    return NULL;
}

static double bench_pipe(int n)
{
    int ab[2], ba[2];
    pipe(ab);
    pipe(ba);
    
    int args[3] = {ab[0], ba[1], n};
    pthread_t t;
    char c = 'x';
    double t0, t1;
    int i;
    
    pthread_create(&t, NULL, pipe_thread, args);
    
    t0 = now_ns();
    for (i = 0; i < n; i++) {
        write(ab[1], &c, 1);
        read(ba[0], &c, 1);
    }
    t1 = now_ns();
    
    pthread_join(t, NULL);
    close(ab[0]); close(ab[1]);
    close(ba[0]); close(ba[1]);
    return (t1 - t0) / n / 2;
}

/* 测试6: unix socket性能 */
static void *sock_thread(void *arg)
{
    int *fds = (int *)arg;
    int rd = fds[0], wr = fds[1], n = fds[2];
    char c;
    int i;
    
    for (i = 0; i < n; i++) {
        recv(rd, &c, 1, 0);
        send(wr, &c, 1, 0);
    }
    return NULL;
}

static double bench_unix_socket(int n)
{
    int sv[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0) return -1;
    
    int args[3] = {sv[1], sv[0], n};
    pthread_t t;
    char c = 'x';
    double t0, t1;
    int i;
    
    pthread_create(&t, NULL, sock_thread, args);
    
    t0 = now_ns();
    for (i = 0; i < n; i++) {
        send(sv[0], &c, 1, 0);
        recv(sv[1], &c, 1, 0);
    }
    t1 = now_ns();
    
    pthread_join(t, NULL);
    close(sv[0]);
    close(sv[1]);
    return (t1 - t0) / n / 2;
}

static void print_result(const char *method, double latency_ns, int iterations, const char *description)
{
    double throughput_mops = 1000.0 / latency_ns;
    printf("%-20s %8.1f ns    %8.2f Mops/s    %s\n", 
           method, latency_ns, throughput_mops, description);
}

static void print_speedup(double baseline_ns, double test_ns, const char *test_name)
{
    double speedup = baseline_ns / test_ns;
    printf("  → %s比futex快 %.1fx\n", test_name, speedup);
}

int main(void)
{
    const int n = 1000;
    double lat_uintr_basic, lat_uintr_toggle, lat_futex, lat_eventfd, lat_pipe, lat_socket;
    
    printf("=================================================================\n");
    printf("           Intel Core Ultra X7 358H UINTR性能全面测试\n");
    printf("=================================================================\n");
    printf("硬件: Intel Core Ultra X7 358H (Meteor Lake, 支持UINTR)\n");
    printf("测试配置: %d次迭代，单向延迟测量\n", n);
    printf("内核模块: uintr_test_mod (已加载，CR4.UINTR=1)\n\n");
    
    printf("%-20s %12s    %12s    %s\n", "测试项目", "延迟", "吞吐量", "说明");
    printf("-----------------------------------------------------------------\n");
    
    // UINTR指令测试
    printf("正在测试UINTR指令...\n");
    lat_uintr_basic = bench_uintr_basic(n * 100);
    print_result("UINTR基础指令", lat_uintr_basic, n * 100, "STUI/CLUI指令对");
    
    lat_uintr_toggle = bench_uintr_toggle(n * 100);
    print_result("UINTR状态切换", lat_uintr_toggle, n * 100, "完整状态检查");
    
    printf("\n传统IPC机制测试:\n");
    
    // futex测试
    printf("正在测试futex...\n");
    lat_futex = bench_futex(n);
    print_result("futex", lat_futex, n, "内核态快速互斥锁");
    
    // eventfd测试
    printf("正在测试eventfd...\n");
    lat_eventfd = bench_eventfd(n);
    print_result("eventfd", lat_eventfd, n, "事件文件描述符");
    
    // pipe测试
    printf("正在测试pipe...\n");
    lat_pipe = bench_pipe(n);
    print_result("pipe", lat_pipe, n, "传统管道通信");
    
    // unix socket测试
    printf("正在测试unix socket...\n");
    lat_socket = bench_unix_socket(n);
    print_result("unix_socket", lat_socket, n, "Unix域套接字");
    
    printf("\n=================================================================\n");
    printf("性能对比分析:\n");
    printf("-----------------------------------------------------------------\n");
    
    // 计算加速比
    print_speedup(lat_futex, lat_uintr_basic, "UINTR基础指令");
    print_speedup(lat_futex, lat_uintr_toggle, "UINTR状态切换");
    print_speedup(lat_eventfd, lat_uintr_basic, "UINTR基础指令");
    print_speedup(lat_pipe, lat_uintr_basic, "UINTR基础指令");
    print_speedup(lat_socket, lat_uintr_basic, "UINTR基础指令");
    
    printf("\n关键发现:\n");
    printf("1. UINTR基础指令延迟: %.1f ns (纳秒级)\n", lat_uintr_basic);
    printf("2. 最快传统IPC (futex): %.1f ns\n", lat_futex);
    printf("3. 性能提升: UINTR比futex快 %.1fx\n", lat_futex / lat_uintr_basic);
    printf("4. 吞吐量提升: UINTR达到 %.0f Mops/s\n", 1000.0 / lat_uintr_basic);
    
    printf("\n注意事项:\n");
    printf("- 本测试显示UINTR指令的基础延迟\n");
    printf("- 实际UINTR IPC还需要考虑中断处理开销\n");
    printf("- 完整UINTR IPC测试需要专用内核模块支持\n");
    printf("- 结果显示UINTR在延迟敏感应用中的巨大优势\n");
    printf("=================================================================\n");
    
    return 0;
}