# SPDK (Storage Performance Development Kit)

## 一、什么是 SPDK

SPDK（Storage Performance Development Kit）是由 Intel 发起并开源的**高性能用户态存储开发套件**，现由 Linux 基金会下的 SPDK 项目维护。它的核心理念与 DPDK 一脉相承——**将存储 I/O 路径从内核搬到用户态**，通过轮询模式、零拷贝、无锁设计等手段，最大限度地压榨 NVMe SSD 等高速存储设备的性能。

传统 Linux 内核存储栈（Block Layer → I/O Scheduler → SCSI/NVMe Driver → 中断处理）在 HDD 时代设计合理，但面对现代 NVMe SSD（单盘可达数百万 IOPS）时，内核栈本身的开销（中断、上下文切换、锁竞争）反而成了瓶颈。SPDK 正是为了解决这一问题而生。

## 二、SPDK 的核心特性

### 2.1 用户态 NVMe 驱动

SPDK 提供了完整的用户态 NVMe 驱动，应用程序通过 VFIO/UIO 直接操作 NVMe 控制器的寄存器和提交/完成队列（SQ/CQ），完全绕过内核 NVMe 驱动和 Block Layer。

### 2.2 轮询模式（Polling）

与 DPDK 类似，SPDK 不依赖中断通知 I/O 完成，而是通过**主动轮询完成队列**来检测 I/O 结果。在高 IOPS 场景下，轮询开销远低于中断处理开销。

### 2.3 异步无锁 I/O

SPDK 采用**run-to-completion**线程模型：每个线程独占一个 CPU 核心和一组 I/O 队列，线程之间不共享数据，因此无需加锁。所有 I/O 操作都是异步的，通过回调函数处理完成事件。

### 2.4 Bdev（块设备）抽象层

SPDK 提供了一个通用的块设备抽象层（`bdev`），将不同后端（NVMe、AIO、内存盘、Ceph RBD、逻辑卷等）统一为一致的接口，上层应用无需关心底层存储细节。

### 2.5 基于 DPDK 的内存管理

SPDK 底层复用了 DPDK 的 EAL（环境抽象层），包括大页内存、NUMA 感知的内存分配、CPU 亲和性等能力。

### 2.6 NVMe-oF Target

SPDK 内置了高性能的 NVMe over Fabrics（NVMe-oF）Target 实现，支持 RDMA（RoCE/InfiniBand）和 TCP 传输，使远端主机可以通过网络以接近本地 NVMe 的性能访问存储。

## 三、SPDK 的架构

```
┌──────────────────────────────────────────────────────┐
│                    上层应用 / Target                    │
│   (NVMe-oF Target, iSCSI Target, vhost, 自定义应用)    │
├──────────────────────────────────────────────────────┤
│                   Bdev 块设备抽象层                     │
│  ┌────────┬────────┬────────┬────────┬─────────────┐ │
│  │ NVMe   │  AIO   │ Malloc │  RBD   │ Logical Vol │ │
│  │ Bdev   │ Bdev   │ Bdev   │ Bdev   │   (lvol)    │ │
│  └────────┴────────┴────────┴────────┴─────────────┘ │
├──────────────────────────────────────────────────────┤
│                  SPDK 核心库 (libspdk)                  │
│  ┌──────────┬──────────┬───────────┬───────────────┐ │
│  │  thread  │   nvme   │   bdev    │    json-rpc   │ │
│  │ (线程模型)│(NVMe驱动)│ (块设备层) │  (管理接口)    │ │
│  └──────────┴──────────┴───────────┴───────────────┘ │
├──────────────────────────────────────────────────────┤
│              DPDK EAL（环境抽象层）                      │
│        大页内存 / CPU 亲和性 / VFIO/UIO                  │
├──────────────────────────────────────────────────────┤
│           NVMe SSD / 网络设备 (RDMA/TCP)                │
└──────────────────────────────────────────────────────┘
```

## 四、SPDK 的应用场景

| 应用场景 | 说明 |
|---------|------|
| **高性能存储后端** | 数据库（MySQL、PostgreSQL）的存储加速引擎 |
| **NVMe-oF Target** | 通过 RDMA/TCP 共享 NVMe SSD，构建高性能共享存储 |
| **iSCSI Target** | 高性能用户态 iSCSI Target |
| **虚拟化 I/O 加速** | 通过 vhost-user 为虚拟机提供高性能块设备后端 |
| **分布式存储** | Ceph 的 SPDK 后端加速方案（BlueStore + SPDK） |
| **云原生存储** | 容器持久化存储加速 |
| **嵌入式存储网关** | 轻量级高性能存储转发网关 |
| **自定义存储应用** | 利用 Bdev 层构建自定义存储逻辑（压缩、加密、去重） |

## 五、SPDK 线程模型

SPDK 采用独特的 **Reactor + 轮询器（Poller）** 线程模型：

```
Reactor 线程（绑定到 CPU 核心）
  │
  ├── Poller 1: NVMe I/O 完成队列轮询
  ├── Poller 2: 网络事件轮询
  ├── Poller 3: 自定义定时任务
  └── ...
```

- **Reactor**：每个 CPU 核心运行一个 Reactor 线程，以死循环方式运行注册的 Poller
- **Poller**：执行特定的轮询任务（检查 I/O 完成、处理网络请求等）
- **线程间通信**：通过无锁消息传递（`spdk_thread_send_msg`），而非共享内存加锁

这种模型确保：
- 每个线程独立运行，无锁竞争
- I/O 路径上没有上下文切换
- 所有操作异步完成，不会阻塞

## 六、如何使用 SPDK

### 6.1 环境要求

- **操作系统**：Linux（推荐内核 4.14+）、FreeBSD
- **存储设备**：NVMe SSD（用户态驱动场景）
- **编译工具**：GCC / Clang、Make、Python 3、Meson、Ninja
- **依赖库**：libaio、libuuid、libssl、libnuma 等

### 6.2 下载与编译

```bash
# 克隆 SPDK 源码
git clone https://github.com/spdk/spdk.git
cd spdk

# 初始化子模块（包含 DPDK）
git submodule update --init

# 安装系统依赖
sudo scripts/pkgdep.sh

# 配置与编译
./configure
make -j$(nproc)
```

### 6.3 系统配置

```bash
# 一键完成环境配置（大页内存分配 + NVMe 设备解绑内核驱动）
sudo scripts/setup.sh

# 该脚本会自动完成：
# 1. 分配大页内存（默认 2048 个 2MB 大页）
# 2. 将 NVMe 设备从内核 nvme 驱动解绑
# 3. 绑定到 vfio-pci 或 uio_pci_generic

# 恢复设备到内核驱动
sudo scripts/setup.sh reset
```

### 6.4 使用内置工具验证

#### 识别 NVMe 设备

```bash
sudo ./build/examples/identify -r trtype:PCIe traddr:0000:04:00.0
```

#### 运行性能测试（perf）

```bash
# 对指定 NVMe 设备进行 4KB 随机读测试
sudo ./build/examples/perf -r 'trtype:PCIe traddr:0000:04:00.0' \
    -q 128 -o 4096 -w randread -t 10
```

参数说明：
- `-q 128`：队列深度 128
- `-o 4096`：I/O 大小 4KB
- `-w randread`：随机读工作负载
- `-t 10`：运行 10 秒

### 6.5 编写第一个 SPDK 应用

以下是一个使用 SPDK Bdev 层进行异步读操作的简化示例：

```c
#include "spdk/stdinc.h"
#include "spdk/bdev.h"
#include "spdk/env.h"
#include "spdk/event.h"
#include "spdk/blob_bdev.h"
#include "spdk/log.h"

struct my_context {
    struct spdk_bdev *bdev;
    struct spdk_bdev_desc *desc;
    struct spdk_io_channel *ch;
    char *buf;
    uint32_t buf_size;
};

static void read_complete(struct spdk_bdev_io *bdev_io, bool success, void *cb_arg)
{
    struct my_context *ctx = cb_arg;

    if (success) {
        SPDK_NOTICELOG("Read completed successfully, first byte: 0x%02x\n",
                       (unsigned char)ctx->buf[0]);
    } else {
        SPDK_ERRLOG("Read failed!\n");
    }

    spdk_bdev_free_io(bdev_io);
    spdk_put_io_channel(ctx->ch);
    spdk_bdev_close(ctx->desc);
    spdk_app_stop(success ? 0 : -1);
}

static void start_io(void *arg)
{
    struct my_context *ctx = arg;
    uint32_t block_size;
    int rc;

    /* 打开 Bdev 设备 */
    rc = spdk_bdev_open_ext("Nvme0n1", true, NULL, NULL, &ctx->desc);
    if (rc) {
        SPDK_ERRLOG("Cannot open bdev: %s\n", spdk_strerror(-rc));
        spdk_app_stop(-1);
        return;
    }

    ctx->bdev = spdk_bdev_desc_get_bdev(ctx->desc);
    ctx->ch = spdk_bdev_get_io_channel(ctx->desc);
    block_size = spdk_bdev_get_block_size(ctx->bdev);

    /* 分配 DMA 对齐的缓冲区 */
    ctx->buf_size = block_size;
    ctx->buf = spdk_dma_zmalloc(ctx->buf_size, block_size, NULL);

    /* 提交异步读请求：读取第 0 个块 */
    rc = spdk_bdev_read(ctx->desc, ctx->ch, ctx->buf, 0,
                        ctx->buf_size, read_complete, ctx);
    if (rc) {
        SPDK_ERRLOG("Submit read failed\n");
        spdk_app_stop(-1);
    }
}

int main(int argc, char **argv)
{
    struct spdk_app_opts opts;
    struct my_context ctx = {};

    spdk_app_opts_init(&opts, sizeof(opts));
    opts.name = "my_spdk_app";

    int rc = spdk_app_start(&opts, start_io, &ctx);

    spdk_dma_free(ctx.buf);
    spdk_app_fini();
    return rc;
}
```

### 6.6 编译自定义应用

```bash
# 方法一：使用 SPDK 的 pkg-config
gcc -O3 -o my_spdk_app my_spdk_app.c \
    $(pkg-config --cflags spdk_bdev spdk_event) \
    $(pkg-config --libs spdk_bdev spdk_event)

# 方法二：在 SPDK 源码树内使用 Makefile
# 在 SPDK 的 app/ 目录下创建子目录，编写 Makefile 引入 SPDK 构建系统
```

### 6.7 运行应用

```bash
# 运行自定义应用（需提供 JSON 配置文件或使用 JSON-RPC 动态配置）
sudo ./my_spdk_app --json config.json

# 示例 config.json：
# {
#   "subsystems": [
#     {
#       "subsystem": "bdev",
#       "config": [
#         {
#           "method": "bdev_nvme_attach_controller",
#           "params": {
#             "name": "Nvme0",
#             "trtype": "PCIe",
#             "traddr": "0000:04:00.0"
#           }
#         }
#       ]
#     }
#   ]
# }
```

## 七、SPDK 与传统内核存储栈的对比

| 维度 | 传统内核存储栈 | SPDK |
|------|--------------|------|
| 运行空间 | 内核态 | 用户态 |
| I/O 通知 | 中断驱动 | 轮询（Polling） |
| I/O 路径 | VFS → Block Layer → Driver | App → Bdev → NVMe PMD |
| 上下文切换 | 系统调用 + 中断 | 无 |
| 锁竞争 | Block Layer 全局锁、队列锁 | 无锁（线程隔离） |
| 4KB 随机读延迟 | ~10-15 μs | ~3-5 μs |
| 单核 IOPS | ~200K-400K | ~1M+ |
| CPU 占用 | 按需使用 | 100% 占用（轮询核） |
| 文件系统支持 | 完整（ext4, xfs, btrfs...） | 有限（BlobFS 或外挂 FUSE） |
| 开发复杂度 | 低（POSIX API） | 高（异步回调模型） |

## 八、SPDK 管理工具

### JSON-RPC 管理接口

SPDK 提供了基于 Unix Domain Socket 的 JSON-RPC 管理接口，可以在运行时动态管理存储资源：

```bash
# 查看所有 bdev 设备
sudo scripts/rpc.py bdev_get_bdevs

# 动态挂载 NVMe 设备
sudo scripts/rpc.py bdev_nvme_attach_controller \
    -b Nvme0 -t PCIe -a 0000:04:00.0

# 创建逻辑卷存储池
sudo scripts/rpc.py bdev_lvol_create_lvstore Nvme0n1 lvs0

# 创建逻辑卷
sudo scripts/rpc.py bdev_lvol_create -l lvs0 lvol0 1024

# 启动 NVMe-oF Target 子系统
sudo scripts/rpc.py nvmf_create_subsystem nqn.2024-01.io.spdk:cnode1 \
    -a -s SPDK00000001
```

## 九、SPDK 与 DPDK 的关系

| 方面 | DPDK | SPDK |
|------|------|------|
| 目标领域 | 网络数据面加速 | 存储数据面加速 |
| 核心抽象 | ethdev（以太网设备） | bdev（块设备） |
| 关系 | 独立框架 | 底层依赖 DPDK 的 EAL |
| 设备类型 | NIC（网卡） | NVMe SSD、virtio-blk |
| 共同点 | 用户态驱动、轮询模式、大页内存、CPU 亲和性、无锁设计 |

简单来说：**DPDK 加速网络 I/O，SPDK 加速存储 I/O，SPDK 站在 DPDK 的肩膀上**。

## 十、参考资源

- 官方网站：https://spdk.io
- 官方文档：https://spdk.io/doc/
- API 参考：https://spdk.io/doc/api/
- GitHub 仓库：https://github.com/spdk/spdk
- 入门指南：https://spdk.io/doc/getting_started.html
- JSON-RPC 接口文档：https://spdk.io/doc/jsonrpc.html
- 性能报告：https://spdk.io/doc/performance_reports.html
