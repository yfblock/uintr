# DPDK (Data Plane Development Kit)

## 一、什么是 DPDK

DPDK（Data Plane Development Kit）是由 Intel 发起并开源的**高性能数据面开发套件**，现由 Linux 基金会下的 DPDK 项目维护。它提供了一组用户态的库和驱动，使应用程序能够**绕过内核网络协议栈**，直接在用户态完成网络数据包的收发和处理，从而实现极低延迟、极高吞吐量的网络 I/O。

传统 Linux 内核网络栈在处理数据包时会经历：硬件中断 → 内核态处理 → 数据拷贝 → 上下文切换 → 用户态接收。这些环节在高速网络（10GbE、25GbE、100GbE）场景下会成为严重的性能瓶颈。DPDK 的核心思想就是**将数据面从内核搬到用户态**，消除这些开销。

## 二、DPDK 的核心特性

### 2.1 轮询模式驱动（PMD, Poll Mode Driver）

DPDK 不依赖中断来通知数据包到达，而是使用**轮询模式**持续检查网卡队列。这消除了中断上下文切换的开销，在高流量场景下效率远高于中断驱动。

### 2.2 用户态驱动（UIO / VFIO）

DPDK 通过 UIO（Userspace I/O）或 VFIO（Virtual Function I/O）框架将网卡设备映射到用户态，应用程序可以直接操作网卡的寄存器和 DMA 缓冲区，无需经过内核协议栈。

### 2.3 大页内存（Hugepages）

DPDK 使用大页内存（2MB 或 1GB 页）来减少 TLB（Translation Lookaside Buffer）未命中，降低内存访问延迟，提高数据包缓冲区的访问效率。

### 2.4 CPU 亲和性与独占核

DPDK 支持将线程绑定到指定 CPU 核心（CPU affinity），并结合 Linux 的 `isolcpus` 隔离 CPU，确保数据面线程不受调度器干扰，获得稳定的处理性能。

### 2.5 无锁数据结构

DPDK 提供高效的无锁环形队列（`rte_ring`）等数据结构，用于核间通信和数据包传递，避免了锁竞争带来的性能损失。

### 2.6 内存池（Mempool）

通过预分配的内存池（`rte_mempool`）管理数据包缓冲区（`rte_mbuf`），避免运行时频繁的内存分配和释放。

## 三、DPDK 的作用与应用场景

| 应用场景 | 说明 |
|---------|------|
| **高性能路由/交换** | 替代内核转发，实现线速数据包转发（如 FD.io VPP） |
| **网络功能虚拟化（NFV）** | 虚拟防火墙、负载均衡器、NAT 网关等 |
| **软件定义网络（SDN）** | 高性能 OpenFlow 交换机（如 OVS-DPDK） |
| **入侵检测/防御系统** | 高吞吐量的 DPI（深度包检测）引擎 |
| **5G 用户面** | UPF（User Plane Function）加速 |
| **高频交易** | 超低延迟网络通信 |
| **存储网络** | NVMe-oF、iSCSI 加速（如 SPDK 底层使用 DPDK） |

## 四、DPDK 的架构

```
┌─────────────────────────────────────────────────┐
│                  用户态应用程序                    │
├─────────────────────────────────────────────────┤
│              DPDK 核心库 (librte_*)               │
│  ┌──────────┬──────────┬──────────┬───────────┐ │
│  │ rte_eal  │rte_mempool│ rte_ring │rte_ethdev │ │
│  │ (环境抽象)│ (内存池)  │(环形队列)│ (以太网)   │ │
│  └──────────┴──────────┴──────────┴───────────┘ │
├─────────────────────────────────────────────────┤
│         PMD 驱动 (ixgbe, i40e, mlx5, virtio)     │
├─────────────────────────────────────────────────┤
│              UIO / VFIO 内核模块                   │
├─────────────────────────────────────────────────┤
│                   硬件网卡 (NIC)                   │
└─────────────────────────────────────────────────┘
```

## 五、如何使用 DPDK

### 5.1 环境要求

- **操作系统**：Linux（推荐内核 4.14+）、FreeBSD
- **CPU**：x86_64（SSE 4.2+）、ARM64、RISC-V（实验性）
- **编译工具**：Meson（≥ 0.49）、Ninja、GCC / Clang、pkg-config
- **Python**：≥ 3.6（构建脚本依赖）
- **内核模块**：vfio-pci（推荐）或 uio_pci_generic / igb_uio

### 5.2 下载与编译

```bash
# 下载 DPDK 源码（以 23.11 LTS 为例）
wget https://fast.dpdk.org/rel/dpdk-23.11.tar.xz
tar xf dpdk-23.11.tar.xz
cd dpdk-23.11

# 使用 Meson 构建
meson setup build
cd build
ninja

# 安装到系统（可选）
sudo ninja install
sudo ldconfig
```

### 5.3 系统配置

#### 配置大页内存

```bash
# 分配 1024 个 2MB 大页
echo 1024 | sudo tee /sys/kernel/mm/hugepages/hugepages-2048kB/nr_hugepages

# 挂载 hugetlbfs
sudo mkdir -p /dev/hugepages
sudo mount -t hugetlbfs nodev /dev/hugepages
```

#### 绑定网卡到 DPDK 驱动

```bash
# 加载 vfio-pci 模块
sudo modprobe vfio-pci

# 查看网卡状态
./usertools/dpdk-devbind.py --status

# 将网卡绑定到 vfio-pci（先 down 掉网卡）
sudo ip link set enp3s0 down
sudo ./usertools/dpdk-devbind.py --bind=vfio-pci 0000:03:00.0
```

### 5.4 编写第一个 DPDK 程序

以下是一个最简示例，初始化 DPDK 环境并收发数据包：

```c
#include <stdio.h>
#include <rte_eal.h>
#include <rte_ethdev.h>
#include <rte_mbuf.h>

#define RX_RING_SIZE 1024
#define TX_RING_SIZE 1024
#define NUM_MBUFS    8191
#define MBUF_CACHE   250
#define BURST_SIZE   32

int main(int argc, char *argv[])
{
    struct rte_mempool *mbuf_pool;
    struct rte_eth_conf port_conf = {0};
    uint16_t port_id = 0;
    uint16_t nb_rx, i;
    struct rte_mbuf *bufs[BURST_SIZE];

    /* 初始化 EAL */
    int ret = rte_eal_init(argc, argv);
    if (ret < 0)
        rte_exit(EXIT_FAILURE, "EAL init failed\n");

    /* 创建内存池 */
    mbuf_pool = rte_pktmbuf_pool_create("MBUF_POOL", NUM_MBUFS,
        MBUF_CACHE, 0, RTE_MBUF_DEFAULT_BUF_SIZE, rte_socket_id());
    if (!mbuf_pool)
        rte_exit(EXIT_FAILURE, "Cannot create mbuf pool\n");

    /* 配置以太网端口 */
    ret = rte_eth_dev_configure(port_id, 1, 1, &port_conf);
    if (ret < 0)
        rte_exit(EXIT_FAILURE, "Cannot configure port\n");

    /* 设置 RX/TX 队列 */
    ret = rte_eth_rx_queue_setup(port_id, 0, RX_RING_SIZE,
        rte_eth_dev_socket_id(port_id), NULL, mbuf_pool);
    ret = rte_eth_tx_queue_setup(port_id, 0, TX_RING_SIZE,
        rte_eth_dev_socket_id(port_id), NULL);

    /* 启动端口 */
    ret = rte_eth_dev_start(port_id);
    if (ret < 0)
        rte_exit(EXIT_FAILURE, "Cannot start port\n");

    printf("DPDK port %u started, waiting for packets...\n", port_id);

    /* 主循环：轮询接收数据包 */
    for (;;) {
        nb_rx = rte_eth_rx_burst(port_id, 0, bufs, BURST_SIZE);
        if (nb_rx > 0) {
            printf("Received %u packets\n", nb_rx);
            /* 将收到的包直接转发回去 */
            uint16_t nb_tx = rte_eth_tx_burst(port_id, 0, bufs, nb_rx);
            /* 释放未成功发送的包 */
            for (i = nb_tx; i < nb_rx; i++)
                rte_pktmbuf_free(bufs[i]);
        }
    }

    return 0;
}
```

### 5.5 编译应用程序

```bash
# 使用 pkg-config 获取 DPDK 编译和链接参数
gcc -O3 -o my_dpdk_app my_dpdk_app.c $(pkg-config --cflags --libs libdpdk)
```

### 5.6 运行应用程序

```bash
# 基本运行（EAL 参数在 -- 之前）
sudo ./my_dpdk_app -l 0-3 -n 4 -- -p 0x1

# 常用 EAL 参数说明：
#   -l 0-3     使用 CPU 核心 0~3
#   -n 4       内存通道数
#   --socket-mem 1024  在 NUMA 节点 0 上分配 1024MB 大页
#   -a 0000:03:00.0    白名单指定 PCI 设备
```

## 六、DPDK 与传统内核网络栈的对比

| 维度 | 传统内核网络栈 | DPDK |
|------|--------------|------|
| 运行空间 | 内核态 | 用户态 |
| 数据包通知 | 硬件中断 + 软中断 | 轮询（Polling） |
| 内存拷贝 | 多次拷贝 | 零拷贝 / 最少拷贝 |
| 上下文切换 | 频繁（中断/系统调用） | 无（用户态完成） |
| 延迟 | 微秒级 | 亚微秒级 |
| 吞吐量（64B 小包） | ~1 Mpps | ~80+ Mpps（单核） |
| CPU 占用 | 按需使用 | 100% 占用（轮询核） |
| 开发复杂度 | 低（Socket API） | 高（需理解底层细节） |
| 通用性 | 支持所有协议 | 需自行实现协议栈 |

## 七、常用 DPDK 生态工具

- **DPDK Test-pmd**：内置的数据包转发测试工具
- **FD.io VPP**：基于 DPDK 的高性能用户态协议栈
- **OVS-DPDK**：DPDK 加速的 Open vSwitch
- **SPDK**：基于 DPDK 技术的存储加速框架
- **Pktgen-DPDK**：高性能流量生成器
- **TRex**：基于 DPDK 的流量生成与分析平台

## 八、参考资源

- 官方网站：https://www.dpdk.org
- 官方文档：https://doc.dpdk.org/guides/
- API 参考：https://doc.dpdk.org/api/
- GitHub 仓库：https://github.com/DPDK/dpdk
- 示例程序：https://doc.dpdk.org/guides/sample_app_ug/index.html
