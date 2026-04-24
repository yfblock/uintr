/*
 * 检测CPU是否支持UINTR指令
 * 使用CPUID指令直接查询CPU特性
 */
#include <stdio.h>
#include <stdint.h>

static void cpuid(uint32_t leaf, uint32_t subleaf, uint32_t *eax, uint32_t *ebx, uint32_t *ecx, uint32_t *edx)
{
    __asm__ volatile("cpuid"
                     : "=a"(*eax), "=b"(*ebx), "=c"(*ecx), "=d"(*edx)
                     : "a"(leaf), "c"(subleaf));
}

int main(void)
{
    uint32_t eax, ebx, ecx, edx;
    
    printf("=== CPU UINTR 支持检测 ===\n\n");
    
    // 获取CPU信息
    cpuid(0, 0, &eax, &ebx, &ecx, &edx);
    printf("CPU厂商: ");
    printf("%.4s%.4s%.4s\n", (char*)&ebx, (char*)&edx, (char*)&ecx);
    
    // 检查是否支持扩展特性叶子7
    if (eax < 7) {
        printf("CPU不支持CPUID叶子7，无UINTR支持\n");
        return 1;
    }
    
    // 获取扩展特性 (CPUID.07H:0H)
    cpuid(7, 0, &eax, &ebx, &ecx, &edx);
    printf("\nCPUID.07H:0H 结果:\n");
    printf("EAX: 0x%08x\n", eax);
    printf("EBX: 0x%08x\n", ebx);
    printf("ECX: 0x%08x\n", ecx);
    printf("EDX: 0x%08x\n", edx);
    
    // 检查UINTR支持 (EDX bit 5)
    int uintr_supported = (edx >> 5) & 1;
    printf("\nUINTR支持检查:\n");
    printf("EDX[5] (UINTR): %d %s\n", uintr_supported, uintr_supported ? "✓ 支持" : "✗ 不支持");
    
    // 检查其他相关特性
    printf("\n其他相关特性:\n");
    printf("EBX[20] (SMAP): %d %s\n", (ebx >> 20) & 1, (ebx >> 20) & 1 ? "✓" : "✗");
    printf("EBX[7] (SMEP): %d %s\n", (ebx >> 7) & 1, (ebx >> 7) & 1 ? "✓" : "✗");
    printf("ECX[2] (UMIP): %d %s\n", (ecx >> 2) & 1, (ecx >> 2) & 1 ? "✓" : "✗");
    printf("EDX[20] (CET_IBT): %d %s\n", (edx >> 20) & 1, (edx >> 20) & 1 ? "✓" : "✗");
    
    // 如果支持子叶子1，也检查一下
    if (eax >= 1) {
        cpuid(7, 1, &eax, &ebx, &ecx, &edx);
        printf("\nCPUID.07H:1H 结果:\n");
        printf("EAX: 0x%08x\n", eax);
        printf("EBX: 0x%08x\n", ebx);
        printf("ECX: 0x%08x\n", ecx);
        printf("EDX: 0x%08x\n", edx);
    }
    
    printf("\n=== 检测结果 ===\n");
    if (uintr_supported) {
        printf("✓ 您的CPU支持UINTR指令！\n");
        printf("  可以运行完整的UINTR性能测试\n");
        return 0;
    } else {
        printf("✗ 您的CPU不支持UINTR指令\n");
        printf("  只能运行传统IPC性能测试\n");
        return 1;
    }
}