# Intel VMFUNC

## 一、什么是 VMFUNC

VMFUNC（VM Functions）是 Intel VT-x 虚拟化扩展中的一条特殊指令（操作码 `NP 0F 01 D4`），允许运行在 **VMX non-root 模式**（即虚拟机内部）的软件**直接调用特定的处理器功能，而无需触发 VM Exit**。

在传统虚拟化中，客户机（Guest）与宿主机（Host/Hypervisor）之间的任何交互都需要经历一次 VM Exit → Hypervisor 处理 → VM Entry 的完整流程，开销通常在**数百到数千个 CPU 周期**。VMFUNC 打破了这一限制——它允许客户机在不离开 non-root 模式的情况下完成某些特定操作，将开销降低到接近普通函数调用的水平。

目前 Intel 定义的 VM 函数中，最重要的是 **VM Function 0: EPTP Switching（EPT 指针切换）**，它允许客户机在预配置的多个 EPT（扩展页表）之间快速切换，实现高效的地址空间 / 保护域切换。

## 二、背景知识

### 2.1 VMX 操作模式

```
┌─────────────────────────────────┐
│         VMX Root 模式            │
│      (Hypervisor / VMM)         │
│   拥有完整硬件控制权               │
├─────────────────────────────────┤
│  VM Exit ↑              ↓ VM Entry
├─────────────────────────────────┤
│       VMX Non-Root 模式          │
│        (Guest OS / 应用)         │
│   受限执行，敏感操作触发 VM Exit    │
│                                 │
│   ★ VMFUNC 在此执行，无需 VM Exit │
└─────────────────────────────────┘
```

### 2.2 EPT（Extended Page Table，扩展页表）

EPT 是 Intel VT-x 提供的二级地址转换机制：

```
Guest 虚拟地址 (GVA)
    │  Guest 页表 (CR3)
    ▼
Guest 物理地址 (GPA)
    │  EPT (由 EPTP 指向)
    ▼
Host 物理地址 (HPA)
```

- **EPTP**（Extended Page Table Pointer）：存储在 VMCS 中，指向 EPT 页表层级结构的根
- 每个 EPTP 定义了一组完整的 GPA → HPA 映射关系
- 不同的 EPTP 可以为**同一个 GPA 映射到不同的 HPA**，或赋予**不同的访问权限**（读/写/执行）

### 2.3 VMCS（Virtual Machine Control Structure）

VMCS 是 Hypervisor 为每个虚拟 CPU 维护的控制结构，包含：
- Guest 状态（寄存器、段描述符等）
- Host 状态
- VM 执行控制域（控制哪些操作触发 VM Exit）
- VM Exit / VM Entry 控制域
- **EPTP 字段**（当前使用的 EPT 指针）
- **EPTP List 地址**（VMFUNC 使用的 EPTP 列表）

## 三、VMFUNC 指令详解

### 3.1 指令格式

```asm
VMFUNC
```

- 操作码：`NP 0F 01 D4`
- 输入：`EAX` = VM Function 编号
- 对于 EPTP Switching（EAX=0）：`ECX` = EPTP 列表索引（0 ~ 511）
- 无输出，不修改任何寄存器和标志位
- 仅在 VMX non-root 模式下可执行（Guest 内核态和用户态均可）

### 3.2 执行流程（EPTP Switching, EAX=0）

```
Guest 执行 VMFUNC (EAX=0, ECX=index)
    │
    ├── 检查 "enable VM functions" 是否启用
    │     └── 未启用 → #UD（未定义指令异常）
    │
    ├── 检查 EAX < 64 且对应 VM function 位已设置
    │     └── 不满足 → VM Exit (exit reason 59)
    │
    ├── 检查 ECX < 512
    │     └── ECX ≥ 512 → VM Exit (exit reason 59)
    │
    ├── 从 EPTP List[ECX] 读取 8 字节 EPTP 值
    │
    ├── 检查 EPTP 值是否合法
    │     └── 不合法 → VM Exit (exit reason 59)
    │
    ├── 将新 EPTP 写入 VMCS 的 EPTP 字段
    │
    ├── 更新 TLB 关联（无需 flush）
    │
    └── 继续执行下一条指令（无 VM Exit!）
```

### 3.3 EPTP List

EPTP List 是一个由 Hypervisor 预先配置的 4KB 页面，包含最多 **512 个 8 字节 EPTP 条目**：

```
EPTP List (4KB, 物理地址存储在 VMCS 中)
┌─────────────┐  Index 0
│ EPTP Entry 0 │  ← 例如：默认地址空间
├─────────────┤  Index 1
│ EPTP Entry 1 │  ← 例如：隔离域 A 的地址空间
├─────────────┤  Index 2
│ EPTP Entry 2 │  ← 例如：隔离域 B 的地址空间
├─────────────┤
│     ...      │
├─────────────┤  Index 511
│EPTP Entry 511│
└─────────────┘

每个 EPTP Entry (8 字节):
  Bits 2:0   - EPT 页表类型 (通常 6 = Write-Back)
  Bits 5:3   - EPT 页表级数减 1 (通常 3 = 4 级页表)
  Bits 11:6  - 保留
  Bits N-1:12 - EPT 根页表的物理页帧号
```

Guest 只能从这个预配置的列表中选择，**不能自行构造 EPTP 值**——安全性由 Hypervisor 保证。

### 3.4 TLB 行为

VMFUNC 执行 EPTP 切换时的 TLB 处理是其性能优异的关键：

- **启用 VPID 时（通常情况）**：VMFUNC **不刷新 TLB**。处理器会自动根据新 EPTP 值创建和使用新的 guest-physical 及 combined 映射，与当前 VPID 和 PCID 关联
- **未启用 VPID 时**：会使与 VPID 0 相关的 combined 映射失效

这意味着在典型配置下，EPTP 切换的开销极低——不需要 TLB flush 这一通常最昂贵的操作。

## 四、Hypervisor 侧配置

要启用 VMFUNC，Hypervisor 需要在 VMCS 中进行以下配置：

### 4.1 启用 VM 执行控制

```
Primary Processor-Based VM-Execution Controls:
  Bit 31: "Activate secondary controls" = 1

Secondary Processor-Based VM-Execution Controls:
  Bit 13: "Enable VM functions" = 1
  Bit 1:  "Enable EPT" = 1        (EPTP Switching 的前提)
```

### 4.2 配置 VM Function Controls

```
VM-Function Controls (64-bit VMCS field):
  Bit 0: "EPTP Switching" = 1     (启用 EPTP 切换功能)
  其他位保留，必须为 0
```

### 4.3 配置 EPTP List

```
EPTP-List Address (64-bit VMCS field):
  = EPTP List 页面的宿主物理地址 (4KB 对齐)
```

### 4.4 伪代码示例

```c
/* Hypervisor 侧：为 vCPU 配置 VMFUNC + EPTP Switching */

/* 1. 分配并填充 EPTP List */
uint64_t *eptp_list = alloc_page();  // 4KB 对齐

/* 填充多个 EPT 条目 */
eptp_list[0] = make_eptp(ept_root_default);   // 默认地址空间
eptp_list[1] = make_eptp(ept_root_domain_a);  // 隔离域 A
eptp_list[2] = make_eptp(ept_root_domain_b);  // 隔离域 B

/* 2. 写入 VMCS */
vmcs_write64(EPTP_LIST_ADDRESS, virt_to_phys(eptp_list));
vmcs_write64(VM_FUNCTION_CONTROLS, 0x1);  // Bit 0 = EPTP Switching

/* 3. 启用 Secondary Controls 中的 VM Functions */
uint32_t secondary = vmcs_read32(SECONDARY_VM_EXEC_CONTROL);
secondary |= SECONDARY_EXEC_ENABLE_VMFUNC;
secondary |= SECONDARY_EXEC_ENABLE_EPT;
vmcs_write32(SECONDARY_VM_EXEC_CONTROL, secondary);
```

### 4.5 Guest 侧调用

```c
/* Guest 侧（内核态或用户态均可）：切换到 EPTP 索引 1 */
static inline void vmfunc_eptp_switch(uint32_t index)
{
    asm volatile (
        "mov $0, %%eax\n\t"   /* EAX = 0: EPTP Switching */
        "mov %0, %%ecx\n\t"   /* ECX = EPTP List 索引 */
        "vmfunc\n\t"
        :
        : "r" (index)
        : "eax", "ecx", "memory"
    );
}

/* 切换到隔离域 A */
vmfunc_eptp_switch(1);
/* 此刻 GPA→HPA 映射已切换，后续内存访问使用新 EPT */

/* 执行隔离域 A 中的代码... */

/* 切换回默认域 */
vmfunc_eptp_switch(0);
```

## 五、性能特征

### 5.1 与 VM Exit 的开销对比

| 操作 | 典型开销 | 说明 |
|------|---------|------|
| 普通函数调用 | ~1-5 ns | 基线 |
| **VMFUNC (EPTP Switch)** | **~100-200 ns** | **无 VM Exit，硬件直接完成** |
| VMCALL → VM Exit → VM Entry | ~1000-3000 ns | 完整的 VMX 模式切换 |
| 传统 Hypercall 往返 | ~2000-5000 ns | 包含 Hypervisor 处理逻辑 |

VMFUNC 比完整的 VM Exit/Entry 快一个数量级，这使得它适合高频调用场景。

### 5.2 为什么这么快

1. **无模式切换**：不需要 VMX non-root → root → non-root 的转换
2. **无状态保存/恢复**：不需要保存和恢复完整的 Guest/Host 寄存器状态
3. **无 TLB Flush**（VPID 启用时）：硬件自动维护 TLB 一致性
4. **纯硬件操作**：处理器直接修改 VMCS 中的 EPTP 字段

## 六、应用场景与代表性系统

### 6.1 SkyBridge — 微内核快速 IPC

**发表于 EuroSys 2019**

传统微内核的进程间通信（IPC）需要经过内核，涉及地址空间切换和上下文切换。SkyBridge 利用 VMFUNC 让进程直接切换 EPT（即切换地址空间），绕过内核：

```
传统微内核 IPC:
  进程 A → 系统调用 → 内核 → 切换页表 → 进程 B
  开销: ~数千周期

SkyBridge IPC:
  进程 A → VMFUNC (切换 EPTP) → 进程 B
  开销: ~数百周期
```

性能提升：IPC 微基准测试提升 1.49x – 19.6x，真实应用吞吐量提升 81.9% – 9.59x（在 seL4、Fiasco.OC、Zircon 上验证）。

### 6.2 LVDs — 轻量级内核隔离

**发表于 VEE 2020**

LVDs（Lightweight Virtualization Domains）利用 VMFUNC + EPT 切换隔离 Linux 内核中的设备驱动：

```
┌──────────────────┐     VMFUNC      ┌──────────────────┐
│  内核核心域        │ ←─────────────→ │  驱动隔离域       │
│  (EPTP 0)        │   EPT 切换      │  (EPTP 1)        │
│                  │   ~100-200ns    │                  │
│  内核代码 + 数据   │                 │  驱动代码 + 数据   │
│  (完整访问权限)    │                 │  (受限访问权限)    │
└──────────────────┘                 └──────────────────┘
```

- 驱动程序运行在独立的 EPT 域中，即使驱动被攻破也无法访问内核核心数据
- 域间切换通过 VMFUNC 完成，开销仅 ~100-200 ns，接近普通系统调用
- 支持跨隔离域的无 VM Exit 中断传递

### 6.3 跨域安全隔离

VMFUNC 可用于构建通用的**进程内/内核内隔离框架**：

| 隔离目标 | 传统方案 | VMFUNC 方案 |
|---------|---------|------------|
| 内核驱动隔离 | 用户态驱动（开销大） | EPT 域隔离（开销小） |
| 进程内沙箱 | MPK / SFI | EPTP 切换 |
| 微内核 IPC | 内核中转 | 直接 EPTP 切换 |
| 可信执行环境 | Intel SGX | EPT 域（不同取舍） |

### 6.4 虚拟化安全增强

- **EPTI（EPT-based Isolation）**：类似 KPTI，但通过 EPT 而非页表隔离内核和用户地址空间
- **内存视图切换**：在同一 VM 中创建多个内存视图（如只读视图、可执行视图），用 VMFUNC 快速切换

## 七、安全考量

### 7.1 安全保证

- Guest 只能从 Hypervisor 预配置的 EPTP List 中选择，**不能自定义 EPT 映射**
- Hypervisor 控制每个 EPT 域的 GPA → HPA 映射和权限（R/W/X）
- VMFUNC 不修改任何通用寄存器和标志位（除了 EPTP 切换本身）

### 7.2 安全挑战

**Confused Deputy 攻击**

恶意代码可能在切换到高权限 EPT 域后，利用该域的权限执行未授权操作。防御手段：
- 切换目标域中设置严格的入口点（trampoline），禁止从任意位置开始执行
- 结合代码签名或控制流完整性（CFI）

**TOCTOU 问题**

在域切换前后，共享内存中的数据可能被另一个域修改。需要仔细设计共享内存的同步协议。

**栈和寄存器泄露**

VMFUNC 不切换栈指针和通用寄存器，域切换后旧域的寄存器内容可能泄露给新域。需要在切换前清理敏感寄存器。

## 八、VMFUNC 与相关技术的对比

| 维度 | VMFUNC (EPTP Switch) | VMCALL (Hypercall) | Intel MPK (PKRU) | Intel SGX |
|------|---------------------|-------------------|-----------------|----------|
| 切换开销 | ~100-200 ns | ~1-3 µs | ~20-30 ns | ~8-15 µs (EENTER) |
| 隔离粒度 | EPT 域（完整地址空间） | Hypervisor 处理 | 页级 R/W 权限 | Enclave |
| 隔离强度 | 强（硬件 EPT 隔离） | 强 | 弱（同进程可绕过） | 最强（加密内存） |
| 最大域数 | 512 | 无限制 | 16 | 取决于 EPC 大小 |
| 需要 Hypervisor | 是（配置 EPTP List） | 是 | 否 | 否 |
| 需要 VM Exit | 否 | 是 | 否 | 否 |
| 适用环境 | VM 内 | VM 内 | 任意用户态 | 任意用户态 |
| Guest 用户态可用 | 是 | 否（通常需 Ring 0） | 是 | 是 |

## 九、硬件支持

### 9.1 支持的处理器

VMFUNC 自 **Intel Haswell** 微架构（2013 年）起引入：

| 微架构 | 代号 | 年份 | VMFUNC 支持 |
|--------|------|------|------------|
| Haswell | 4th Gen Core | 2013 | 首次引入 |
| Broadwell | 5th Gen | 2014 | 支持 |
| Skylake | 6th Gen | 2015 | 支持 |
| Kaby Lake ~ Coffee Lake | 7th-9th Gen | 2016-2018 | 支持 |
| Ice Lake / Tiger Lake | 10th-11th Gen | 2019-2020 | 支持 |
| Alder Lake ~ Raptor Lake | 12th-13th Gen | 2021-2022 | 支持 |
| Sapphire Rapids (Xeon) | 4th Gen Xeon | 2023 | 支持 |

### 9.2 检测 VMFUNC 支持

```c
/* 检测处理器是否支持 VMFUNC */
static bool vmfunc_supported(void)
{
    /* 读取 IA32_VMX_PROCBASED_CTLS2 MSR */
    uint64_t msr = rdmsr(IA32_VMX_PROCBASED_CTLS2);
    /* 检查 "Enable VM functions" 位 (bit 13) 是否允许设置为 1 */
    return (msr >> 32) & (1UL << 13);
}

/* 检测 EPTP Switching 是否支持 */
static bool eptp_switching_supported(void)
{
    /* 读取 IA32_VMX_VMFUNC MSR */
    uint64_t msr = rdmsr(IA32_VMX_VMFUNC);
    /* 检查 bit 0 (EPTP Switching) */
    return msr & 0x1;
}
```

### 9.3 KVM 中的状态

Linux KVM 支持 VMFUNC 的暴露（将能力传递给 Guest），但 **Hyper-V Enlightened VMCS 不支持 VMFUNC**（`VM_FUNCTION_CONTROL` 和 `EPTP_LIST_ADDRESS` 字段在 eVMCS v1 中未实现）。

## 十、参考资源

- Intel SDM Vol. 3C, Chapter 25 — "VM Functions"：https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html
- VMFUNC 指令参考：https://www.felixcloutier.com/x86/VMFUNC.html
- SkyBridge 论文（EuroSys 2019）：*SkyBridge: Fast and Secure Inter-Process Communication for Microkernels*
- LVDs 论文（VEE 2020）：https://ics.uci.edu/~aburtsev/doc/lvds-vee20.pdf
- VMFUNC 隔离安全分析（IEEE S&P Magazine 2023）：https://mars-research.github.io/doc/2023-ieee-sp-mag.pdf
- 深入理解 VMFUNC 指令：http://liujunming.github.io/2024/04/21/深入理解intel-vmfunc指令/
