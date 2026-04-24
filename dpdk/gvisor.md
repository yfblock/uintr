# gVisor

## 一、什么是 gVisor

gVisor 是由 Google 开源的**应用内核（Application Kernel）**，用于为容器提供**安全沙箱隔离**。它不是虚拟机管理程序，也不是简单的系统调用过滤器，而是一个用 Go 语言编写的**用户态操作系统内核**——拦截容器中应用程序的系统调用，在用户态重新实现 Linux 内核的大部分接口（约 200+ 系统调用），从而将应用与宿主内核隔离开来。

传统容器（Docker / containerd）直接共享宿主 Linux 内核，应用的系统调用直接由宿主内核处理。这意味着**内核中的任何漏洞都可能被容器内的恶意程序利用来逃逸**。gVisor 在应用和宿主内核之间插入了一层用户态内核，大幅缩小了攻击面：

```
传统容器:    应用 → 系统调用 → 宿主 Linux 内核 (巨大攻击面)
gVisor:     应用 → 系统调用 → Sentry (用户态内核) → 极少量宿主系统调用
```

gVisor 是 Google Cloud 上 **GKE Sandbox** 的底层技术，在生产环境中大规模运行。

## 二、gVisor 的架构

```
┌─────────────────────────────────────────────────────────┐
│                    容器内应用程序                          │
│            (未修改的 Linux 二进制 / 任意语言)               │
├─────────────────────────────────────────────────────────┤
│                  系统调用拦截层                            │
│           (Systrap / ptrace / KVM 平台)                  │
├─────────────────────────────────────────────────────────┤
│                  Sentry (应用内核)                        │
│  ┌───────────┬───────────┬───────────┬───────────────┐  │
│  │ 系统调用   │  Netstack │   VFS2    │  内存管理      │  │
│  │ 实现层    │ (网络协议栈)│ (虚拟文件  │ (地址空间 /   │  │
│  │          │ TCP/UDP/IP │  系统)    │  页表管理)     │  │
│  ├───────────┼───────────┼───────────┼───────────────┤  │
│  │ 信号处理   │  Socket   │  LISAFS   │  futex /      │  │
│  │          │  抽象      │  协议      │  pipe / epoll │  │
│  └───────────┴───────────┴─────┬─────┴───────────────┘  │
│                                │                        │
├────────────────────────────────┼────────────────────────┤
│                          Gofer │(文件代理进程)            │
│                  独立进程，负责│所有宿主文件系统访问        │
│                          ┌─────┴────┐                   │
│                          │ LISAFS   │                   │
│                          │ 文件协议  │                   │
│                          └─────┬────┘                   │
├────────────────────────────────┼────────────────────────┤
│              seccomp-bpf 过滤层│(二级防御)                │
│        Sentry 和 Gofer 自身仅│允许极少量宿主系统调用       │
├────────────────────────────────┼────────────────────────┤
│                        宿主 Linux 内核                    │
└─────────────────────────────────────────────────────────┘
```

## 三、核心组件

### 3.1 Sentry — 应用内核

Sentry 是 gVisor 的核心，一个用 Go 编写的用户态内核。它：

- **拦截应用的所有系统调用**，在用户态实现 Linux ABI（约 200+ 个系统调用）
- 维护自己的**内存管理**（地址空间、页表、mmap）
- 维护自己的**进程/线程模型**（Task、ThreadGroup）
- 维护自己的**信号处理**、**管道**、**futex**、**epoll** 等内核抽象
- 自带完整的 **TCP/IP 网络协议栈**（Netstack）
- 自带 **VFS2 虚拟文件系统**

Sentry 自身通过 seccomp-bpf 被严格限制，仅允许向宿主内核发起约 50-70 个系统调用（远少于 Linux 的 300+）。

### 3.2 Gofer — 文件代理进程

Gofer 是一个独立的进程，专门负责代替 Sentry 访问宿主文件系统。这种设计的目的是：

- Sentry 自身**完全不接触宿主文件系统**，消除通过文件系统攻击宿主的可能
- Gofer 通过受限的 seccomp 策略运行，仅开放文件相关的系统调用
- Sentry 与 Gofer 之间通过 **LISAFS**（Linux Sandbox File System）协议通信

```
应用: open("/data/file.txt")
  → Sentry: 拦截，通过 LISAFS 请求 Gofer
    → Gofer: 在宿主文件系统上执行真正的 open()
      → 返回文件描述符给 Sentry
        → Sentry 返回给应用
```

### 3.3 runsc — OCI 容器运行时

`runsc`（run Sandboxed Container）是 gVisor 的 OCI 兼容运行时，可以直接替换 `runc`，与 Docker、containerd、Kubernetes 集成：

- 符合 OCI Runtime 规范
- 启动容器时自动创建 Sentry + Gofer 进程
- 管理容器的生命周期（创建、启动、停止、删除）

### 3.4 平台（Platform）— 系统调用拦截机制

gVisor 提供三种平台实现来拦截应用的系统调用：

| 平台 | 机制 | 性能 | 适用场景 |
|------|------|------|---------|
| **Systrap**（默认） | seccomp 的 `SECCOMP_RET_TRAP`，通过 SIGSYS 信号拦截 | 较好 | 通用场景，2023 年起成为默认平台 |
| **ptrace** | `PTRACE_SYSEMU` 拦截系统调用 | 较差 | 兼容性最好，适用于无其他平台支持的环境 |
| **KVM** | 利用 KVM 硬件虚拟化，Sentry 作为客户机 OS 运行 | 最好 | 裸金属服务器，物理机部署 |

### 3.5 Netstack — 用户态网络协议栈

gVisor 自带了一个完整的用户态 TCP/IP 协议栈（Netstack），用 Go 编写：

- 支持 TCP、UDP、ICMP、IPv4、IPv6、ARP
- 支持 raw socket、packet socket
- 通过 AF_PACKET 或 AF_XDP socket 与宿主网络设备交互
- 完全在 Sentry 进程内运行，不依赖宿主内核网络栈

Netstack 也可以脱离 gVisor 独立使用，作为一个通用的用户态网络协议栈库。

gVisor 也支持 **Passthrough 网络模式**（`--network=host`），直接使用宿主内核网络栈，牺牲隔离性换取更好的网络性能。

### 3.6 VFS2 — 虚拟文件系统

VFS2 是 gVisor 的第二代虚拟文件系统层，相比初代 VFS 有显著改进：

- **路径解析优化**：将整条路径一次性发送给 Gofer，而非逐级解析（`stat(/foo/bar/baz)` 从 3 次 RPC 减为 1 次）
- **LISAFS 协议**：替换了原来基于 9P2000.L 的 Gofer 协议，减少 RPC 开销和内存使用
- **减少锁竞争**：改进内部锁设计，提升并发性能
- **更好的 Linux 兼容性**：支持递归绑定挂载等更多特性

## 四、安全模型：纵深防御

gVisor 的安全策略是多层防御（Defense in Depth）：

```
第一层: Sentry 应用内核
  ├── 拦截并重新实现系统调用
  ├── 应用永远不直接接触宿主内核
  └── 实现 bug 仅影响沙箱内部

第二层: Gofer 进程隔离
  ├── 文件系统访问通过独立进程
  └── Sentry 无法直接操作宿主文件

第三层: seccomp-bpf 过滤
  ├── Sentry 自身仅允许 ~50-70 个宿主系统调用
  └── 即使 Sentry 被攻破，仍受 seccomp 限制

第四层: Linux 命名空间 + cgroup
  └── 传统容器隔离作为最后防线
```

这种设计的核心逻辑：**Linux 内核有约 300+ 系统调用，攻击面巨大。gVisor 将攻击面从宿主内核的 300+ 调用缩减到 Sentry 向宿主发起的约 50-70 个调用**。

## 五、gVisor 的应用场景

| 场景 | 说明 |
|------|------|
| **多租户容器平台** | 不可信代码的安全隔离（CI/CD 构建、在线编程平台） |
| **GKE Sandbox** | Google Kubernetes Engine 的安全沙箱功能 |
| **Serverless / FaaS** | Google Cloud Run 底层使用 gVisor 隔离用户函数 |
| **安全敏感型工作负载** | 金融、医疗等对安全合规有严格要求的场景 |
| **不可信第三方代码执行** | 插件系统、沙箱环境、在线 IDE |
| **轻量级替代虚拟机** | 比 VM 更轻量，比普通容器更安全 |

## 六、如何使用 gVisor

### 6.1 安装 runsc

```bash
# 添加 gVisor 仓库密钥和源
sudo apt-get update && sudo apt-get install -y apt-transport-https ca-certificates curl gnupg
curl -fsSL https://gvisor.dev/archive.key | sudo gpg --dearmor -o /usr/share/keyrings/gvisor-archive-keyring.gpg
echo "deb [arch=$(dpkg --print-architecture) signed-by=/usr/share/keyrings/gvisor-archive-keyring.gpg] https://storage.googleapis.com/gvisor/releases release main" | sudo tee /etc/apt/sources.list.d/gvisor.list > /dev/null

# 安装
sudo apt-get update && sudo apt-get install -y runsc

# 验证
runsc --version
```

### 6.2 Docker 集成

```bash
# 将 runsc 注册为 Docker 运行时
sudo runsc install
sudo systemctl restart docker

# 使用 gVisor 运行容器
docker run --runtime=runsc --rm -it ubuntu:latest /bin/bash

# 查看内核信息（会显示 gVisor 的内核版本）
docker run --runtime=runsc --rm ubuntu:latest uname -a
# 输出类似: Linux ... 4.4.0 #1 SMP ... x86_64 GNU/Linux (gVisor 模拟的内核版本)

# 对比：普通容器
docker run --rm ubuntu:latest uname -a
# 输出: 宿主真实的内核版本
```

### 6.3 OCI 标准用法

```bash
# 从 Docker 镜像提取根文件系统
mkdir -p bundle/rootfs
docker export $(docker create ubuntu:latest) | tar -xf - -C bundle/rootfs

# 生成 OCI 配置
cd bundle
runsc spec

# 运行容器
sudo runsc run my-container

# 查看运行状态
sudo runsc list

# 停止并删除
sudo runsc kill my-container
sudo runsc delete my-container
```

### 6.4 Kubernetes 集成

#### 创建 RuntimeClass

```yaml
apiVersion: node.k8s.io/v1
kind: RuntimeClass
metadata:
  name: gvisor
handler: runsc
```

#### 在 Pod 中使用

```yaml
apiVersion: v1
kind: Pod
metadata:
  name: secure-pod
spec:
  runtimeClassName: gvisor
  containers:
  - name: app
    image: nginx:latest
    ports:
    - containerPort: 80
```

#### GKE Sandbox

```bash
# 创建启用 gVisor 的节点池
gcloud container node-pools create sandbox-pool \
    --cluster=my-cluster \
    --sandbox type=gvisor \
    --machine-type=e2-standard-4

# 部署时指定 runtimeClassName: gvisor
```

### 6.5 运行时配置

```bash
# 指定平台（默认 systrap）
docker run --runtime=runsc -e RUNSC_FLAGS="--platform=kvm" --rm ubuntu:latest

# 网络模式选择
# sandbox 模式（默认）：使用 Netstack 用户态协议栈
docker run --runtime=runsc --rm nginx:latest

# host 模式：使用宿主内核网络栈（性能更好，隔离性降低）
docker run --runtime=runsc --network=host --rm nginx:latest

# 启用调试日志
docker run --runtime=runsc -e RUNSC_FLAGS="--debug --debug-log=/tmp/runsc/" --rm ubuntu:latest
```

## 七、性能特征

### 7.1 性能开销来源

gVisor 的性能开销分为两类：

**结构性开销（Structural Costs）**— 架构本身带来的不可避免的开销：
- 系统调用需要经过拦截层（Systrap/ptrace/KVM），增加每次系统调用的延迟
- Sentry 进程占用额外内存
- 文件操作需要经过 Gofer 进程的 RPC 开销

**实现性开销（Implementation Costs）**— 可以逐步优化的开销：
- Netstack 网络协议栈性能不如 Linux 内核协议栈成熟
- 文件系统操作受 Gofer RPC 延迟影响
- 部分系统调用实现尚未充分优化

### 7.2 性能基准

| 工作负载类型 | 相对原生 Linux 的开销 | 说明 |
|------------|---------------------|------|
| CPU 密集型 | ~0%（几乎无开销） | 计算不涉及系统调用 |
| 内存密集型 | 5-10% | 页错误处理增加延迟 |
| 系统调用密集型 | 2-10× | 每次系统调用增加拦截开销 |
| 网络 I/O（Netstack） | 2-3× | 用户态协议栈开销 |
| 文件 I/O | 2-5× | Gofer RPC 开销 |
| 大部分真实应用 | 5-30% | 综合场景开销适中 |

### 7.3 适用场景建议

- **适合**：网络服务（Web 服务器、API 网关）、CPU 密集型计算、安全敏感型工作负载
- **不太适合**：高频文件 I/O、系统调用极度密集的场景、对延迟极度敏感的场景

## 八、gVisor 与相关技术的对比

| 维度 | 普通容器 (runc) | gVisor (runsc) | Kata Containers | 虚拟机 (KVM) |
|------|----------------|----------------|-----------------|-------------|
| 隔离机制 | 命名空间 + cgroup | 用户态内核 | 轻量级 VM | 硬件虚拟化 |
| 安全性 | 低（共享内核） | 高（攻击面小） | 高（独立内核） | 最高 |
| 启动时间 | ~100 ms | ~200 ms | ~1-2 s | ~3-10 s |
| 内存开销 | ~数 MB | ~20-50 MB | ~100-200 MB | ~200+ MB |
| 性能（CPU） | 原生 | 接近原生 | 接近原生 | 接近原生 |
| 性能（I/O） | 原生 | 有开销（2-5×） | 接近原生 | 接近原生 |
| Linux 兼容性 | 完整 | 大部分（200+ syscall） | 完整 | 完整 |
| 部署密度 | 最高 | 高 | 中 | 低 |
| 实现语言 | Go (runc) | Go | Go + QEMU(C) | C (QEMU) |

## 九、gVisor 的 Netstack 作为独立库

Netstack 可以脱离 gVisor 独立使用，作为 Go 语言的用户态网络协议栈库：

```go
import (
    "gvisor.dev/gvisor/pkg/tcpip"
    "gvisor.dev/gvisor/pkg/tcpip/stack"
    "gvisor.dev/gvisor/pkg/tcpip/network/ipv4"
    "gvisor.dev/gvisor/pkg/tcpip/transport/tcp"
)

func main() {
    s := stack.New(stack.Options{
        NetworkProtocols:   []stack.NetworkProtocolFactory{ipv4.NewProtocol},
        TransportProtocols: []stack.TransportProtocolFactory{tcp.NewProtocol},
    })
    // 创建 NIC、绑定地址、监听端口...
}
```

许多项目复用了 Netstack，例如：
- **Tailscale / WireGuard-Go**：用户态 VPN 的网络协议栈
- **Gvisor-TAP-Vsock**：Podman Machine 的网络方案

## 十、参考资源

- 官方网站：https://gvisor.dev
- 架构指南：https://gvisor.dev/docs/architecture_guide/
- GitHub 仓库：https://github.com/google/gvisor
- 安全模型：https://gvisor.dev/docs/architecture_guide/security/
- 性能指南：https://gvisor.dev/docs/architecture_guide/performance/
- Docker 快速开始：https://gvisor.dev/docs/user_guide/quick_start/docker/
- Kubernetes 集成：https://gvisor.dev/docs/user_guide/quick_start/kubernetes/
- GKE Sandbox 文档：https://cloud.google.com/kubernetes-engine/docs/concepts/sandbox-pods
- Systrap 平台博客：https://gvisor.dev/blog/2023/04/28/systrap-release/
- NSDI 2023 论文（gVisor 网络优化）：https://gvisor.dev/blog/2024/02/01/seccomp/
