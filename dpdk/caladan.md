# Caladan

## 一、什么是 Caladan

Caladan 是由 MIT CSAIL 开发的**微秒级干扰感知 CPU 调度系统**，发表于 OSDI 2020（*Caladan: Mitigating Interference at Microsecond Timescales*）。它的核心创新在于：**用快速核心重分配（Fast Core Allocation）替代传统的资源分区（Resource Partitioning），在微秒时间尺度上缓解共享资源竞争带来的性能干扰**。

在数据中心中，延迟敏感型应用（如 memcached、Web 服务）和批处理任务（如机器学习训练、大数据分析）通常混合部署在同一台服务器上以提高资源利用率。但共享 CPU 缓存、内存带宽、超线程等资源会导致严重的性能干扰——尤其体现在尾部延迟急剧恶化。

传统方案通过资源分区（如 Intel CAT、cgroup cpuset）隔离应用，但分区是静态或粗粒度的，无法跟上微秒级的负载波动。Caladan 的做法截然不同：它不分区资源，而是在**每 5 微秒**的粒度上动态调整每个应用的 CPU 核心数量，让延迟敏感型应用在需要时立即获得更多资源。

实验表明：在混合部署 memcached 和带 GC 的批处理任务时，Caladan 的尾部延迟比最先进的资源分区系统 Parties 好 **11000 倍**（52 µs vs 580 ms）。

## 二、Caladan 的架构

```
┌──────────────────────────────────────────────────────────────┐
│                       服务器 (多核 CPU)                        │
│                                                              │
│  ┌──────────────────────────────────────────────────────┐    │
│  │                   IOKernel (独占 1 个核心)              │    │
│  │  ┌────────────┬─────────────────┬─────────────────┐  │    │
│  │  │ 数据包转发  │ 核心分配决策引擎   │ 资源竞争监控    │  │    │
│  │  │ (NIC ↔ App)│ (每 5µs 决策一次) │ (LLC/HT/带宽)  │  │    │
│  │  └────────────┴─────────────────┴─────────────────┘  │    │
│  └──────────────────────┬───────────────────────────────┘    │
│                         │ 核心分配 / 数据包转发                │
│    ┌────────────────────┼────────────────────────┐           │
│    │                    │                        │           │
│    ▼                    ▼                        ▼           │
│  ┌──────────────┐  ┌──────────────┐  ┌──────────────────┐   │
│  │ 应用 A 运行时  │  │ 应用 B 运行时 │  │ 应用 C 运行时     │   │
│  │ (延迟敏感型)   │  │ (批处理)     │  │ (延迟敏感型)      │   │
│  │              │  │              │  │                  │   │
│  │ ┌──────────┐ │  │ ┌──────────┐ │  │ ┌──────────────┐ │   │
│  │ │ M:N 线程  │ │  │ │ M:N 线程  │ │  │ │ M:N 线程     │ │   │
│  │ │ 调度器    │ │  │ │ 调度器    │ │  │ │ 调度器       │ │   │
│  │ ├──────────┤ │  │ ├──────────┤ │  │ ├──────────────┤ │   │
│  │ │ 网络协议栈 │ │  │ │ 网络协议栈 │ │  │ │ 网络协议栈    │ │   │
│  │ │ (TCP/UDP) │ │  │ │ (TCP/UDP) │ │  │ │ (TCP/UDP)    │ │   │
│  │ └──────────┘ │  │ └──────────┘ │  │ └──────────────┘ │   │
│  │  2~N 个核心   │  │  1~M 个核心  │  │  2~K 个核心      │   │
│  └──────────────┘  └──────────────┘  └──────────────────┘   │
│                                                              │
├──────────────────────────────────────────────────────────────┤
│              ksched 内核模块 (绕过 Linux 调度器)                │
├──────────────────────────────────────────────────────────────┤
│                    Linux 宿主内核                              │
├──────────────────────────────────────────────────────────────┤
│           NIC (Mellanox ConnectX-4+ / DPDK 兼容网卡)           │
└──────────────────────────────────────────────────────────────┘
```

## 三、核心组件

### 3.1 IOKernel — 集中式调度核心

IOKernel 是 Caladan 的控制平面，独占一个 CPU 核心运行，以轮询方式持续执行以下职责：

**数据包转发**
- 从 NIC 接收数据包，根据流表规则将数据包转发到对应应用的运行时
- 管理 NIC 队列与应用核心之间的映射关系

**核心分配决策**
- 每 5 µs 进行一次决策：是否需要给某个应用增加或减少 CPU 核心
- 通过监控每个应用运行时的状态信号（排队延迟、CPU 利用率）做出决策
- 通过 ksched 内核模块直接操控 CPU 核心的任务分配，绕过 Linux CFS 调度器

**资源竞争监控**
- 监控 LLC（末级缓存）未命中率、内存带宽使用等硬件性能计数器
- 检测超线程之间的干扰
- 当检测到资源竞争时，主动迁移或隔离任务

### 3.2 ksched — 内核调度模块

ksched 是一个 Linux 内核模块，为 IOKernel 提供绕过标准 Linux 调度器的能力：

- 允许在**微秒级**时间尺度上将 CPU 核心分配给特定进程/线程
- 支持快速的核心抢占和重新分配
- 提供比 `sched_setaffinity()` 更低延迟的核心控制接口

### 3.3 Caladan 运行时（Runtime）

每个 Caladan 应用都链接一个用户态运行时库，提供：

**M:N 线程模型**
- 将大量应用级绿色线程（uthread）复用到少量内核线程（kthread）上
- kthread 的数量由 IOKernel 动态调整——应用负载增加时分配更多核心，空闲时回收
- 线程调度在用户态完成，上下文切换开销极低

**用户态网络协议栈**
- 内置高性能 TCP/UDP 协议栈
- 支持两种网络模式：
  - **IOKernel 转发模式**：数据包由 IOKernel 统一接收后转发给应用（默认）
  - **Directpath 模式**：应用运行时直接访问 NIC 队列收发数据包（更高吞吐量，需要 Mellanox ConnectX-4+）

**存储支持**
- 可选启用 SPDK 集成（`CONFIG_SPDK=y`），通过用户态 NVMe 驱动实现高性能存储 I/O

## 四、核心设计：快速核心分配 vs 资源分区

### 传统资源分区的问题

```
时间轴:  ─────|──────────|──────────|──────────|──────────|
              t0         t1         t2         t3         t4

资源分区:  [App A: 8核] [App B: 8核]    ← 静态分配，不随负载变化
           App A 突发请求 → 8核不够 → 排队 → 尾部延迟飙升
           App B 此刻空闲 → 8核浪费

Caladan:   [App A: 4核] [App B: 12核]   ← 动态调整
      5µs后 [App A: 10核] [App B: 6核]  ← App A 突发，立即获得更多核心
      5µs后 [App A: 6核] [App B: 10核]  ← App A 突发结束，核心回收
```

### Caladan 的核心分配策略

Caladan 支持两种基于范围的核心分配策略：

**延迟范围策略（Delay Range）**
- 监控应用的请求排队延迟
- 当排队延迟超过上限阈值（如 4 µs）→ 分配更多核心
- 当排队延迟低于下限阈值（如 1 µs）→ 回收核心给其他应用

**利用率范围策略（Utilization Range）**
- 监控应用的 CPU 利用率
- 当利用率超过上限（如 95%）→ 分配更多核心
- 当利用率低于下限（如 75%）→ 回收核心

这两种策略都在 IOKernel 中以 5 µs 的周期执行，反应速度比 Linux CFS（ms 级）快 3 个数量级。

## 五、Caladan 的性能

### 核心实验结果

混合部署 memcached（延迟敏感）+ 带 GC 的批处理任务：

| 系统 | 99th 尾部延迟 | CPU 利用率 |
|------|-------------|-----------|
| Parties（资源分区） | 580 ms | 高 |
| Shenango（Caladan 前身） | ~100 µs | 中 |
| **Caladan** | **52 µs** | **高** |
| 提升倍数（vs Parties） | **11,000×** | — |

### 性能优势来源

1. **微秒级响应**：5 µs 周期检测并重分配核心，远快于任何分区方案
2. **超线程感知**：检测到 HT 干扰时主动迁移任务，避免共享执行单元的性能损失
3. **缓存层级感知**：监控 LLC 未命中率，当 LLC 竞争加剧时调整核心分配
4. **零浪费**：延迟敏感型应用闲置时核心立即让给批处理任务，批处理任务让步时延迟几乎为零

## 六、Caladan 的应用场景

| 场景 | 说明 |
|------|------|
| **延迟敏感型服务混合部署** | memcached、Redis 等 KV 存储与批处理任务共存 |
| **数据中心资源整合** | 提高服务器利用率的同时保障 SLA |
| **微服务基础设施** | 大量微服务混合部署，需要微秒级性能保障 |
| **高性能网络应用** | 用户态协议栈 + 内核旁路 + 动态核心分配 |
| **数据库混合部署** | OLTP（延迟敏感）与 OLAP（批处理）共存 |
| **Junction 的调度基础** | Junction LibOS 底层使用 Caladan 做核心分配 |

## 七、如何使用 Caladan

### 7.1 环境要求

- **操作系统**：Ubuntu 18.04 – 24.04（已测试）
- **内核**：Linux 4.15+（Directpath 需要 5.0+）
- **网卡**：
  - Mellanox ConnectX-4 及以上（推荐，支持 Directpath）
  - 或任何 DPDK 支持的网卡（ixgbe、i40e、ice、bnxt 等）
- **CPU**：x86_64，支持硬件性能计数器

### 7.2 安装依赖

```bash
sudo apt install make gcc cmake pkg-config libnl-3-dev libnl-route-3-dev \
    libnuma-dev uuid-dev libssl-dev libaio-dev libcunit1-dev \
    libclang-dev libncurses-dev meson python3-pyelftools
```

### 7.3 编译构建

```bash
# 克隆仓库
git clone https://github.com/shenango/caladan.git
cd caladan

# 初始化子模块（DPDK、SPDK、rdma-core）
make submodules

# 可选：编辑 build/config 启用功能
# CONFIG_SPDK=y      启用 SPDK 存储支持
# CONFIG_DEBUG=y      启用调试模式
# CONFIG_DIRECTPATH=y 启用 Directpath（需要 Mellanox 网卡）

# 编译 Caladan 核心（IOKernel + 运行时库）
make clean && make -j$(nproc)

# 编译 ksched 内核模块
pushd ksched
make clean && make
popd

# 系统配置（大页内存、网卡绑定等）
sudo ./scripts/setup_machine.sh
```

### 7.4 安装 Rust 工具链（构建示例应用）

```bash
curl https://sh.rustup.rs -sSf | sh -s -- -y --default-toolchain=nightly
source $HOME/.cargo/env
```

### 7.5 启动 IOKernel

```bash
# 加载 ksched 内核模块
sudo insmod ksched/ksched.ko

# 启动 IOKernel（简单模式，5µs 周期的范围策略）
sudo ./iokerneld simple

# 或指定策略
sudo ./iokerneld simple range_policy interval 5
```

### 7.6 应用配置文件

每个 Caladan 应用需要一个配置文件（例如 `app.config`）：

```ini
# 基本配置
host_addr 192.168.1.100
host_netmask 255.255.255.0
host_gateway 192.168.1.1
runtime_kthreads 4
runtime_guaranteed_kthreads 2
runtime_spinning_kthreads 1

# 延迟范围策略参数
runtime_qdelay_lower_thresh_ns 1000
runtime_qdelay_upper_thresh_ns 4000

# 或利用率范围策略参数
# runtime_util_lower_thresh 0.75
# runtime_util_upper_thresh 0.95

# 可选：启用 Directpath（需要 Mellanox 网卡）
# enable_directpath 1
```

参数说明：

| 参数 | 说明 |
|------|------|
| `host_addr` | 应用的 IP 地址 |
| `runtime_kthreads` | 最大可用核心数 |
| `runtime_guaranteed_kthreads` | 保证最低核心数 |
| `runtime_spinning_kthreads` | 始终轮询的核心数（保证最低延迟） |
| `runtime_qdelay_*_thresh_ns` | 延迟范围策略的上下限（纳秒） |

### 7.7 编写 Caladan 应用

#### C 语言示例

```c
#include <runtime/runtime.h>
#include <runtime/tcp.h>

static void main_handler(void *arg)
{
    struct netaddr laddr = { .ip = 0, .port = 8080 };
    tcpconn_t *c;
    tcpqueue_t *q;

    tcp_listen(laddr, 128, &q);
    printf("Listening on port 8080\n");

    while (true) {
        tcp_accept(q, &c);

        char buf[1024];
        ssize_t ret = tcp_read(c, buf, sizeof(buf));
        if (ret > 0) {
            tcp_write(c, buf, ret);  // echo
        }
        tcp_close(c);
    }
}

int main(int argc, char *argv[])
{
    /* 初始化 Caladan 运行时，进入 main_handler */
    return runtime_init(argv[1], main_handler, NULL);
}
```

#### Rust 语言示例

Caladan 提供了 Rust 绑定，可通过 `apps/` 目录下的示例了解用法：

```bash
# 编译 Rust 示例（负载生成器）
cd apps/loadgen
cargo build --release

# 运行（第一个参数是配置文件路径）
sudo ./target/release/loadgen app.config
```

### 7.8 编译并运行自定义应用

```bash
# 编译 C 应用（链接 Caladan 运行时库）
gcc -O3 -o my_app my_app.c \
    -I /path/to/caladan/inc \
    -L /path/to/caladan/ \
    -lruntime -lnet -lbase -lpthread -ldl

# 运行（需要先启动 IOKernel）
sudo ./my_app app.config
```

## 八、Caladan 的网络模式

### IOKernel 转发模式（默认）

```
NIC → IOKernel (独占核心，轮询 NIC 队列)
         │
         ├──→ 应用 A 运行时 (根据流表分发)
         ├──→ 应用 B 运行时
         └──→ 应用 C 运行时
```

- IOKernel 统一接收所有数据包，根据五元组分发
- 适合中等吞吐量场景，IOKernel 核心可能成为瓶颈

### Directpath 模式

```
NIC Queue 1 ←→ 应用 A 运行时 (直接访问 NIC 队列)
NIC Queue 2 ←→ 应用 B 运行时
NIC Queue 3 ←→ 应用 C 运行时
IOKernel 仅负责核心分配，不参与数据包转发
```

- 应用直接收发数据包，IOKernel 不在数据路径上
- 吞吐量更高（接近硬件线速）
- 需要 Mellanox ConnectX-4+ 网卡和 OFED 驱动

配置方式：在应用配置文件中添加 `enable_directpath 1`。

## 九、技术演进脉络

```
Shenango (NSDI 2019)
  │  首个微秒级核心重分配系统
  │  IOKernel 每 5µs 做一次核心分配决策
  │  局限：未处理共享资源竞争（LLC、HT 等）
  │
  ▼
Caladan (OSDI 2020)
  │  在 Shenango 基础上增加：
  │  ├── LLC 竞争感知
  │  ├── 超线程干扰检测与缓解
  │  ├── 基于范围的核心分配策略
  │  └── 硬件性能计数器监控
  │
  ▼
Junction (NSDI 2024)
     在 Caladan 基础上构建 LibOS：
     ├── 用户态 Linux 系统调用实现
     ├── 运行未修改的 Linux 应用
     ├── 高密度部署（数千实例）
     └── NIC 硬件队列隔离
```

## 十、与相关系统的对比

| 维度 | Linux CFS | cgroup cpuset | Parties（分区） | Shenango | Caladan |
|------|----------|--------------|----------------|---------|---------|
| 核心分配粒度 | ~ms | 静态 | ~ms | 5 µs | 5 µs |
| LLC 竞争感知 | 否 | 否 | 是（分区） | 否 | 是（动态） |
| HT 干扰感知 | 否 | 否 | 是（分区） | 否 | 是（动态） |
| 方法 | 时间片 | 静态分区 | 资源分区 | 快速重分配 | 快速重分配 |
| 混合部署尾部延迟 | 差 | 中 | 中 | 好 | 最好 |
| CPU 利用率 | 高 | 低（静态浪费） | 高 | 高 | 高 |
| 需要专用运行时 | 否 | 否 | 否 | 是 | 是 |
| 内核旁路网络 | 否 | 否 | 否 | 是 | 是 |

## 十一、参考资源

- GitHub 仓库：https://github.com/shenango/caladan
- OSDI 2020 论文：https://www.usenix.org/conference/osdi20/presentation/fried
- 论文 PDF：https://pdos.csail.mit.edu/papers/caladan:osdi20.pdf
- Shenango 论文（NSDI 2019）：https://pdos.csail.mit.edu/papers/shenango:nsdi19.pdf
- 核心分配策略仓库：https://github.com/shenango/caladan-policies
- 实验复现工件：https://github.com/joshuafried/caladan-ae
- Adam Belay 研究组：https://abelay.github.io/
