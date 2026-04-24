# Junction

## 一、什么是 Junction

Junction 是由 MIT CSAIL（计算机科学与人工智能实验室）开发的**下一代数据中心操作系统**，发表于 NSDI 2024（*Making Kernel Bypass Practical for the Cloud with Junction*）。它采用 **LibOS（库操作系统）+ 内核旁路（Kernel Bypass）** 架构，将大部分操作系统功能移入用户态，使未经修改的 Linux 应用程序在获得内核旁路级别性能的同时，保持高密度部署能力和安全性。

传统的内核旁路系统（如直接使用 DPDK）虽然性能优异，但存在两大问题：

1. **资源浪费**：每个应用实例需要独占轮询核心和固定内存，难以高密度部署
2. **需要重写应用**：应用必须使用专用 API，无法运行未修改的 Linux 程序

Junction 的目标就是**消除这些妥协**——在不修改应用代码、不浪费资源的前提下，获得内核旁路的全部性能收益。

## 二、Junction 的核心架构

```
┌──────────────────────────────────────────────────────────┐
│                    Junction 实例 (进程)                     │
│  ┌────────────┐  ┌────────────┐  ┌────────────┐         │
│  │  uProc A   │  │  uProc B   │  │  uProc C   │  ...    │
│  │ (未修改的   │  │ (Go/Java/  │  │ (C/C++/    │         │
│  │ Linux 应用) │  │  Python)   │  │  Rust)     │         │
│  └─────┬──────┘  └─────┬──────┘  └─────┬──────┘         │
│        │               │               │                 │
│  ┌─────┴───────────────┴───────────────┴──────────────┐  │
│  │            Junction 内核 (LibOS, 用户态)              │  │
│  │  ┌────────────┬──────────┬───────────┬──────────┐  │  │
│  │  │ 系统调用接口 │ 网络协议栈 │ 文件系统抽象 │ 线程管理 │  │  │
│  │  └────────────┴──────────┴───────────┴──────────┘  │  │
│  └────────────────────────┬───────────────────────────┘  │
│                           │                              │
│  ┌────────────────────────┴───────────────────────────┐  │
│  │         内核旁路 I/O（NIC 队列直接映射到用户态）        │  │
│  │  ┌──────────────┐              ┌─────────────────┐ │  │
│  │  │ 数据包队列    │              │ 事件队列 (CQ)   │ │  │
│  │  │ (RX/TX SQ)   │              │                 │ │  │
│  │  └──────────────┘              └─────────────────┘ │  │
│  └────────────────────────────────────────────────────┘  │
├──────────────────────────────────────────────────────────┤
│                  Caladan 调度器 (独占核心)                  │
│        核心分配 / 事件队列轮询 / 抢占式调度                  │
├──────────────────────────────────────────────────────────┤
│          宿主内核 (最小职责：CPU 和内存复用)                 │
├──────────────────────────────────────────────────────────┤
│                  硬件 (NIC / CPU)                         │
│           NVIDIA ConnectX-5+ / DPDK SoftNIC               │
└──────────────────────────────────────────────────────────┘
```

## 三、核心设计

### 3.1 Junction 实例与 uProc

- **Junction 实例**：宿主内核中的一个进程，内部运行一个 Junction LibOS 内核
- **uProc**：Junction 实例中的用户级进程抽象，类似于 Linux 中的进程。同一实例内的多个 uProc 共享 Junction 内核
- 每个 uProc 可以运行未修改的 Linux 二进制程序（ELF），Junction 内核拦截系统调用并在用户态处理

### 3.2 LibOS 内核

Junction 内核以库的形式与应用运行在同一地址空间中，实现了 Linux 系统调用接口的大部分功能：

- **网络**：完整的 TCP/IP 协议栈，通过内核旁路 NIC 队列直接收发数据包
- **文件系统**：通过宿主内核的页缓存提供文件访问
- **线程**：用户态线程（类似 goroutine / green thread），由 Junction 自行调度
- **信号、管道、epoll** 等 POSIX 接口

由于系统调用在用户态处理，避免了传统的 **用户态 → 内核态 → 用户态** 上下文切换开销。

### 3.3 Caladan 调度器

Junction 集成了 Caladan 微秒级 CPU 调度器，负责：

- **核心分配**：根据各实例的负载动态分配 CPU 核心，无需预先固定
- **集中轮询**：调度器在专用核心上统一轮询所有实例的 NIC 事件队列，开销与活跃核心数（而非实例数）成正比
- **抢占式调度**：可在微秒级时间尺度上抢占核心并重新分配，确保公平性

这是 Junction 实现高密度部署的关键——一个 36 核服务器上，调度器仅用 1 个核心即可管理数千个 Junction 实例。

### 3.4 NIC 队列管理

Junction 利用现代智能网卡（如 NVIDIA ConnectX-5+）的高级特性：

- 每个 Junction 实例分配独立的 NIC 收发队列对（SQ/CQ），数量与其最大核心分配成正比
- 通过硬件直接将数据包送达对应实例，无需软件交换
- 利用 NIC 的事件队列（Event Queue）实现高效的包到达通知，避免纯轮询的 CPU 浪费

对于不支持高级特性的网卡，Junction 可回退到 DPDK SoftNIC 模式运行（性能略有降低）。

## 四、Junction 的关键优势

### 4.1 性能

与原生 Linux 相比：

| 指标 | 提升幅度 |
|------|---------|
| 吞吐量 | 提升 1.6 – 7.0 倍 |
| CPU 效率 | 减少 1.2 – 3.8 倍核心使用 |
| 冷启动时间 | ~3.4 ms（单线程实例） |

性能提升来源：
- 消除系统调用的内核态切换开销
- 消除网络数据包在内核与用户态之间的拷贝
- 用户态线程调度开销远低于内核线程

### 4.2 兼容性

Junction 可以运行**未修改的 Linux 应用**，支持多种语言运行时：

- C / C++ / Rust（通过 LD_PRELOAD 或直接链接）
- Go（通过自定义编译器后端，系统调用直接路由到 Junction 内核）
- Java / Node.js / Python（通过 Junction 的系统调用拦截层）

不需要重写应用代码，这是相对于传统内核旁路系统的重大进步。

### 4.3 高密度部署

| 维度 | 传统内核旁路 (DPDK 直接使用) | Junction |
|------|---------------------------|---------|
| 每实例资源 | 独占核心 + 固定大页内存 | 动态分配，按需使用 |
| 轮询开销 | 与实例数成正比 | 与活跃核心数成正比 |
| 可部署实例数 | 受核心数限制（~数十个） | 数千个 |
| 实例扩展能力 | 比现有内核旁路系统多 19 – 62 倍 |

### 4.4 安全性

- 应用运行在 Junction 实例中，系统调用由用户态 LibOS 处理，极少与宿主内核交互
- 大幅缩小了宿主内核的攻击面
- NIC 队列硬件隔离，不同实例的网络流量互不可见

## 五、Junction 的应用场景

| 场景 | 说明 |
|------|------|
| **云函数 / FaaS** | Junctiond 将 Junction 集成到 faasd，中位延迟降低 37%，P99 延迟降低 63%，吞吐量提升 5 倍 |
| **微服务** | 高密度部署数千个微服务实例，每个实例获得内核旁路性能 |
| **数据库代理** | 低延迟网络 I/O 加速数据库前端代理 |
| **Web 服务器** | 未修改的 Nginx / Node.js 应用直接获得性能提升 |
| **RPC 密集型服务** | 减少每次 RPC 的网络延迟和 CPU 开销 |
| **多租户平台** | 安全隔离 + 高密度 + 高性能的理想组合 |

## 六、与相关系统的对比

| 维度 | Linux 原生 | DPDK (直接使用) | IX / Arrakis | Caladan | Junction |
|------|-----------|----------------|-------------|---------|---------|
| 内核旁路 | 否 | 是 | 是 | 是 | 是 |
| 未修改应用 | 是 | 否 | 否 | 否 | 是 |
| 高密度部署 | 是 | 否 | 否 | 有限 | 是 |
| 动态核心分配 | 是 | 否 | 否 | 是 | 是 |
| 多语言支持 | 是 | C/C++ | C/C++ | C/C++ | 全语言 |
| 安全隔离 | 中（内核攻击面大） | 弱 | 中 | 中 | 强 |
| 网络性能 | 基线 | 最高 | 高 | 高 | 高（接近 DPDK） |

## 七、如何使用 Junction

### 7.1 硬件要求

- **CPU**：现代 x86_64 Intel 或 AMD 处理器
- **NIC**：NVIDIA ConnectX-5 及以上（推荐，支持硬件队列隔离）；其他网卡可通过 DPDK SoftNIC 支持
- **内存**：支持大页内存（Hugepages）

### 7.2 获取源码

```bash
git clone https://github.com/JunctionOS/junction.git
cd junction
```

### 7.3 编译

Junction 的构建系统基于其内部的工具链，通常需要：

```bash
# 安装依赖（以 Ubuntu 为例）
sudo apt install build-essential cmake meson ninja-build \
    libmnl-dev libnl-3-dev libnl-route-3-dev \
    pkg-config python3

# 构建 Junction
mkdir build && cd build
cmake ..
make -j$(nproc)
```

### 7.4 系统配置

```bash
# 分配大页内存
echo 4096 | sudo tee /sys/kernel/mm/hugepages/hugepages-2048kB/nr_hugepages

# 绑定网卡到 VFIO（类似 DPDK 配置）
sudo modprobe vfio-pci
sudo dpdk-devbind.py --bind=vfio-pci <NIC_PCI_ADDR>
```

### 7.5 运行应用

Junction 提供 `junction_run` 命令来启动应用：

```bash
# 在 Junction 实例中运行未修改的 Linux 应用
sudo junction_run -- /path/to/your/application [args...]

# 示例：运行 Redis 服务器
sudo junction_run -- redis-server --port 6379

# 示例：运行 Python Web 应用
sudo junction_run -- python3 app.py

# 示例：运行 Go 编译的服务
sudo junction_run -- ./my_go_service
```

### 7.6 配置参数

Junction 支持通过命令行或配置文件控制实例参数：

```bash
# 指定最大核心数和内存
sudo junction_run --max-cores 4 --mem 512M -- ./my_app

# 指定网络配置
sudo junction_run --ip 10.0.0.100 --netmask 255.255.255.0 --gateway 10.0.0.1 -- ./my_app
```

## 八、Junction 在 FaaS 中的应用：Junctiond

Junctiond 是 Junction 在 FaaS（函数即服务）场景下的扩展，作为 faasd 的执行后端替换 containerd：

```
传统 faasd 架构:
  Gateway → Provider → containerd → Linux 容器 (函数代码)

Junctiond 架构:
  Gateway (Junction 实例) → Provider (Junction 实例) → junctiond → Junction 实例 (函数代码)
```

性能对比（AES 加密函数，600 字节输入）：

| 指标 | faasd + containerd | faasd + Junctiond | 提升 |
|------|-------------------|-------------------|------|
| 中位延迟 | 基线 | -37.33% | 1.6× |
| P99 尾部延迟 | 基线 | -63.42% | 2.7× |
| 函数执行 P99 | 基线 | -81% | 5.3× |
| 最大吞吐量 | 基线 | +5× | 5× |

## 九、Junction 的技术演进脉络

Junction 建立在 MIT CSAIL 多年的系统研究基础上：

```
IX (OSDI 2014)           - 首个数据面 OS，硬件保护 + 内核旁路
       │
       ▼
Shinjuku (NSDI 2019)     - 微秒级抢占式调度
       │
       ▼
Caladan (OSDI 2020)      - 微秒级干扰缓解 + 动态核心分配
       │
       ▼
Junction (NSDI 2024)     - LibOS + 高密度 + 兼容未修改 Linux 应用
       │
       ▼
Junctiond (2024)         - 扩展到 FaaS 运行时
```

每一步都在解决前一代系统的局限性，Junction 是这条演进路线的最新成果。

## 十、参考资源

- GitHub 仓库：https://github.com/JunctionOS/junction
- NSDI 2024 论文：https://www.usenix.org/conference/nsdi24/presentation/fried
- 论文 PDF：https://pdos.csail.mit.edu/papers/junction%3Ansdi24.pdf
- Junctiond 报告：https://arxiv.org/abs/2403.03377
- Caladan 论文（OSDI 2020）：https://pdos.csail.mit.edu/papers/caladan%3Aosdi20.pdf
- Adam Belay 研究组：https://abelay.github.io/
