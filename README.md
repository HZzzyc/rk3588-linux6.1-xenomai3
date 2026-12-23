# rk3588-linux6.1-xenomai3

[![Platform: RK3588](https://img.shields.io/badge/Platform-RK3588-2E7D32)](https://github.com/HZzzyc/rk3588-linux6.1-xenomai3)
[![Kernel: Linux 6.1.99](https://img.shields.io/badge/Kernel-Linux%206.1.99-blue)](kernel/README.md)
[![RTOS: Xenomai 3.2.9 Cobalt + Dovetail](https://img.shields.io/badge/RTOS-Xenomai%203.2.9%20Cobalt%20%2B%20Dovetail-orange)](xenomai-userspace/README.md)
[![License: GPL-2.0](https://img.shields.io/badge/License-GPL--2.0-lightgrey)](LICENSE)

**Embedfire LubanCat-5 V2 · RK3588 · ARM64 real-time Linux**

## English Overview

This repository packages the generic Linux `6.1.99` + Dovetail IRQ pipeline + Xenomai `3.2.9` Cobalt real-time kernel support for the Embedfire LubanCat-5 V2 (Rockchip RK3588) platform, together with the required kernel configuration, userspace build/deployment guidance, and pure Xenomai/Cobalt latency benchmarks. The default device tree keeps both Ethernet controllers assigned to Linux; an optional DTS patch is provided only for dedicated RTnet experiments. The reference board achieved a maximum user-task latency of 5.174 µs under load at a 250 µs period, with zero overruns and mode switches over 30 seconds. The kernel patch is licensed under GPL-2.0. All build and deployment instructions start from the LubanCat SDK Linux 6.1.99 baseline (`1bc19c5208`).

**Clone the repository**

```bash
git clone https://github.com/HZzzyc/rk3588-linux6.1-xenomai3.git
cd rk3588-linux6.1-xenomai3
```

See [build instructions](#5-从零打补丁与编译), [deployment and validation](#6-板端部署与验证), and [benchmark results](benchmarks/results/rk3588-latency-reference.md).

---

## 中文说明

### 1. 项目背景

本项目将 Rockchip/LubanCat SDK 的 Linux 6.1.99 内核与 Dovetail 中断管线、Xenomai 3.2.9 Cobalt 双内核用户态组合，形成一套可复现的通用实时 Linux 构建材料。目标是在嵌入式 ARM64 平台上提供微秒级、低抖动的 Cobalt 实时任务运行环境，并为常见外设（GPIO、PCIe、GICv3、时钟源等）提供中断管线适配。

本仓库只包含通用 Xenomai 实时系统部分：

- 不含任何原厂闭源库、工业协议栈、私有工程文件、密钥或二进制固件；
- 不含内网地址、登录凭据或本机绝对路径；
- 不包含任何板卡镜像、内核模块 `.ko`、动态库 `.so` 或交叉工具链二进制；
- 内核补丁与派生代码遵循 `GPL-2.0`。

### 2. 硬件与内核基线

| 项目 | 值 |
|---|---|
| 板卡 | Embedfire LubanCat-5 V2 |
| SoC | Rockchip RK3588（8 核，4×Cortex-A55 + 4×Cortex-A76） |
| 架构 | AArch64 / `arm64` |
| 内核基线 | Linux `6.1.99`，LubanCat SDK `kernel-6.1` 提交 `1bc19c520831b6d0ca7d7afb4639189a2064e9bc` |
| 内核版本后缀 | `-lbc5-xeno`（`uname -r` 为 `6.1.99-lbc5-xeno`） |
| 实时核心 | Xenomai 3.2.9 Cobalt 双内核 |
| 中断管线 | Dovetail / `CONFIG_IRQ_PIPELINE=y` |
| 默认设备树 | `arch/arm64/boot/dts/rockchip/rk3588-lubancat-5-v2.dts`（双网口仍归属 Linux） |
| 用户态安装前缀 | `/usr/xenomai`（Cobalt / SMP / aarch64） |

### 3. 仓库结构

```text
.
├── README.md
├── LICENSE                              # GPL-2.0
├── .gitignore
├── kernel/
│   ├── README.md                        # 内核改造与构建说明
│   ├── patches/
│   │   ├── 0001-xenomai-3.2.9-dovetail-rk3588.patch     # 主补丁（894 个文件）
│   │   ├── optional/
│   │   │   └── 0001-rk3588-lubancat-5-v2-gmac0-rtnet-isolation.patch
│   │   └── lifecycle/                   # RTDM/RTnet 并发关闭生命周期历史补丁集与审计
│   ├── overlay/                         # 所有新增/修改源码（按原相对路径）
│   └── configs/
│       ├── rk3588_lubancat5_v2_xenomai_defconfig
│       ├── rk3588_lubancat5_v2_xenomai.config
│       └── README.md
├── xenomai-userspace/
│   ├── README.md                        # 上游 3.2.9 获取、编译配置与部署
│   ├── config/configure-args.txt
│   ├── source-manifest.sha256           # 验证源码树的文件级校验清单
│   ├── deployment-manifest.txt          # /usr/xenomai 部署清单（相对路径）
│   └── rootfs-configs/                  # 通用实时 rootfs 配置与定频脚本
├── scripts/
│   ├── apply_patches.sh                 # 参数化补丁检查/应用
│   ├── build_kernel.sh                  # 树外交叉编译 Image + modules
│   └── build_xenomai_userspace.sh       # Xenomai 3.2.9 用户态交叉编译
└── benchmarks/
    ├── README.md
    ├── latency/                         # 官方 latency 自动化 + 通用负载
    ├── cobalt_rt/                       # Cobalt 周期任务 + 多轴 S 曲线 C 基准
    ├── governor/                        # schedutil vs performance A/B 脚本
    └── results/                         # RK3588 实测延迟参考摘要
```

### 4. 核心内核改造模块

主补丁 `kernel/patches/0001-xenomai-3.2.9-dovetail-rk3588.patch` 相对基线提交包含 261 个修改文件与 633 个新增文件，核心模块包括：

1. **Dovetail 中断管线核心**
   - `kernel/irq/pipeline.c`、`kernel/dovetail.c`、`kernel/Kconfig.dovetail`、`kernel/locking/pipeline.c`
   - `include/dovetail/`、`include/linux/irq_pipeline.h`、`include/linux/irqstage.h`、`include/linux/dovetail.h`
   - `arch/arm64/include/dovetail/`、`arch/arm64/kernel/irq_pipeline.c`

2. **ARM64 架构与上下文**
   - 入口/异常/系统调用、信号、`ptrace`、VDSO、FP/SIMD、空闲与上下文跟踪、SMP 启动
   - `arch/arm64/Kconfig`、`arch/arm64/Makefile` 及 `arch/arm64/include/asm/` 下的中断标志与线程信息适配

3. **Xenomai 3.2.9 Cobalt 内核**
   - `kernel/xenomai/`：调度、定时器、时钟、同步、RTDM、POSIX skin、procfs 等
   - `drivers/xenomai/`：RTnet 协议栈、RTpacket、RTDM 驱动、CAN、analogy、autotune 等
   - `include/xenomai/`、`include/trace/events/cobalt-*.h`、`arch/arm64/xenomai/`

4. **Rockchip 平台及外设中断管线适配**
   - `drivers/irqchip/irq-gic-v3.c`、`irq-gic.c`：GIC/GICv3 `IRQCHIP_PIPELINE_SAFE`
   - `drivers/gpio/gpio-rockchip.c`：GPIO v2 `IRQCHIP_PIPELINE_SAFE`
   - `drivers/pinctrl/pinctrl-rockchip.h`、`drivers/base/regmap/regmap-irq.c` 等中断控制器适配
   - `drivers/pci/controller/dwc/pcie-dw-rockchip.c`：`hard_spinlock_t` 与 legacy INTx `IRQCHIP_PIPELINE_SAFE`
   - 时钟源/clockevents、tick、DMA、串口、SPI 等 `IRQ_PIPELINE` 适配

5. **RTDM / RTnet 并发关闭生命周期加固**
   - `kernel/xenomai/rtdm/fd.c`：`close_notified` / 一次性 `close_notify`
   - `drivers/xenomai/net/stack/socket.c` 与 `packet/af_packet.c`：`RT_SOCKET_CLOSING` 唤醒、排空与安全丢弃
   - 默认关闭的隔离 QEMU 测试钩子（`CONFIG_XENO_DRIVERS_NET_RTPACKET_E81_TEST`，生产配置不启用）
   - 历史独立补丁与验证边界说明见 `kernel/patches/lifecycle/README.md`

6. **设备树默认策略**
   - 主补丁**不修改 DTS**：GMAC0/GMAC1 都保持 Linux STMMAC 驱动归属；
   - `kernel/patches/optional/` 仅提供可选的 GMAC0 隔离补丁，供树外 RTnet 网卡驱动实验使用，默认不应用。

### 5. 从零打补丁与编译

#### 5.1 获取 SDK 内核基线与准备构建环境

准备 Linux 构建主机（建议 Debian/Ubuntu）、ARM64 交叉编译工具链和 Embedfire LubanCat SDK（含 `kernel-6.1` 的 Git 历史）。以下依赖安装命令适用于 Debian/Ubuntu：

```bash
sudo apt-get update
sudo apt-get install git build-essential gcc-aarch64-linux-gnu \
  g++-aarch64-linux-gnu bc bison flex libssl-dev libelf-dev \
  libncurses-dev dwarves autoconf automake libtool pkg-config python3
```

获取官方 LubanCat SDK 后，按顶部命令克隆并进入本仓库，再将内核基线克隆到独立工作目录，保留 SDK 原始工作树：

```bash
export SDK_ROOT=/path/to/lubancat-sdk
export KERNEL_SRC="$PWD/../kernel-6.1-xenomai"
export BASELINE_COMMIT=1bc19c520831b6d0ca7d7afb4639189a2064e9bc
git clone --no-local "$SDK_ROOT/kernel-6.1" "$KERNEL_SRC"
git -C "$KERNEL_SRC" checkout --detach "$BASELINE_COMMIT"
git -C "$KERNEL_SRC" rev-parse HEAD
# 期望：1bc19c520831b6d0ca7d7afb4639189a2064e9bc
```

使用该提交对应的 Rockchip/LubanCat 内核源码（包含板级 DTS 与驱动）。

#### 5.2 干跑检查与应用主补丁

```bash
./scripts/apply_patches.sh --check
./scripts/apply_patches.sh
```

如需将 GMAC0 隔离给树外 RTnet 驱动，从同一干净基线选择以下命令组合：

```bash
./scripts/apply_patches.sh --check --with-optional-dts
./scripts/apply_patches.sh --with-optional-dts
```

`apply_patches.sh` 也支持非 Git 内核树（回退 `patch -p1`），并会在 Git 树中核对基线提交。主补丁已包含 RTDM/RTnet 生命周期加固；[历史补丁及审计](kernel/patches/lifecycle/README.md) 用于了解演进过程。

#### 5.3 交叉编译内核、模块与 DTB

```bash
export CROSS_COMPILE=aarch64-linux-gnu-
export OUT_DIR="$PWD/build/kernel"
export JOBS=$(nproc)
./scripts/build_kernel.sh

make -C "$KERNEL_SRC" O="$OUT_DIR" ARCH=arm64 \
  CROSS_COMPILE="$CROSS_COMPILE" -j"$JOBS" dtbs
```

输出：

- `$OUT_DIR/arch/arm64/boot/Image`
- `$OUT_DIR/arch/arm64/boot/dts/rockchip/rk3588-lubancat-5-v2.dtb`
- `$OUT_DIR/modules/lib/modules/6.1.99-lbc5-xeno/`（`modules_install` 输出）
- `$OUT_DIR/.config`

脚本会自动核对 `CONFIG_DOVETAIL=y`、`CONFIG_IRQ_PIPELINE=y`、`CONFIG_XENOMAI=y` 并拒绝 `CONFIG_PREEMPT_RT=y`。配置详情见 [kernel/configs/README.md](kernel/configs/README.md)。

#### 5.4 交叉编译 Xenomai 3.2.9 用户态

上游源码获取方式：

```bash
git clone --depth 1 --branch v3.2.9 \
  https://gitlab.com/Xenomai/xenomai3/xenomai.git ../xenomai-3.2.9
```

也可使用已有 3.2.9 源码树，并以 `xenomai-userspace/source-manifest.sha256` 核对文件：

```bash
export XENOMAI_SRC="$PWD/../xenomai-3.2.9"
export CROSS_COMPILE=aarch64-linux-gnu-
./scripts/build_xenomai_userspace.sh

# 也可以在源码不存在时自动克隆（需联网）：
# ./scripts/build_xenomai_userspace.sh --fetch
```

默认构建输出在 `build/xenomai/{build,dest}`；`DESTDIR` 下的 `/usr/xenomai` 即目标根文件系统安装树。

### 6. 板端部署与验证

#### 6.1 部署

将目标板的 ARM64 rootfs 挂载至构建主机上的工作目录，按板卡现有启动配置安装 `Image` 和 `rk3588-lubancat-5-v2.dtb`（例如由 SDK 打包 boot.img，或更新启动分区与 bootloader 配置所引用的文件）。先备份当前启动文件，并确保内核、DTB、模块来自同一次构建。

```bash
export ROOTFS=/path/to/target-rootfs
sudo mkdir -p "$ROOTFS/lib/modules" "$ROOTFS/usr"
sudo cp -a "$OUT_DIR/modules/lib/modules/." "$ROOTFS/lib/modules/"
sudo cp -a build/xenomai/dest/usr/xenomai "$ROOTFS/usr/"
sudo cp -a xenomai-userspace/rootfs-configs/etc/. "$ROOTFS/etc/"
sudo install -D -m 0755 \
  xenomai-userspace/rootfs-configs/usr/local/sbin/xenomai-rt-performance.sh \
  "$ROOTFS/usr/local/sbin/xenomai-rt-performance.sh"
```

将启动文件与 rootfs 部署到板卡并重启，在目标板上执行：

```bash
sudo ldconfig
# systemd 系统可在需要时启用 debugfs 挂载单元
sudo systemctl enable --now sys-kernel-debug.mount
sudo depmod -a
```

用户态前缀为 `/usr/xenomai`，配套配置参见 [rootfs-configs](xenomai-userspace/rootfs-configs/README.md)。

#### 6.2 启动与核心验证

```bash
# 内核版本（应包含 6.1.99-lbc5-xeno 与 IRQ_PIPELINE/SMP 信息）
uname -a

# Dovetail/Xenomai 启动日志
dmesg | grep -iE 'xenomai|dovetail|pipeline'

# Xenomai ABI 版本
cat /proc/xenomai/version
# 期望输出：3.2.9

# Cobalt 调度统计与中断/时钟信息
cat /proc/xenomai/sched/stat
ls /sys/kernel/debug | head

# 用户态工具与基础功能验证
export PATH=/usr/xenomai/bin:/usr/xenomai/sbin:$PATH
xeno-config --version
xeno-config --core  # cobalt
smokey --help
# 运行选定测试或完整 smoke 测试（按发行版/环境使用 root）
# sudo smokey
```

#### 6.3 官方 latency 与自研基准

```bash
# 官方 latency（安装路径可能为 /usr/xenomai/bin/latency 或 /usr/bin/latency）
sudo /usr/xenomai/bin/latency -T 30 -p 1000 -t 0

# 自动化套件（空载 + 重负载，结果含 CSV）
sudo OUT_DIR=/tmp/xenomai-latency DURATION=30 CASES=all \
  ./benchmarks/latency/run_latency.sh

# Cobalt 周期 + 多轴 S 曲线基准
make -C benchmarks/cobalt_rt XENO_CONFIG=/usr/xenomai/bin/xeno-config
sudo ./benchmarks/cobalt_rt/cobalt_rt_bench 250 8 30 /tmp/cobalt_p250_a8.csv
```

### 7. performance 定频调优与参考结果

#### 7.1 定频脚本

`xenomai-userspace/rootfs-configs/usr/local/sbin/xenomai-rt-performance.sh`（安装到 `/usr/local/sbin/`）提供：

```bash
sudo xenomai-rt-performance.sh apply    # 记录原 governor 并切至 performance
sudo xenomai-rt-performance.sh status   # 查看 governor、cur/max 频率、最高温度
sudo xenomai-rt-performance.sh restore  # 恢复原始 governor
```

脚本遍历 `/sys/devices/system/cpu/cpufreq/policy*`，在 `apply` 时保存原始值到 `/run/xenomai-rt-performance/`，并核验 `scaling_governor=performance` 且 `scaling_cur_freq == scaling_max_freq`。对固定频率平台（无 cpufreq policy）会明确提示且不修改状态。

#### 7.2 `schedutil` 与 `performance` 定频对比

| 对比项 | `schedutil` | `performance`（参考测量） |
|---|---|---|
| 频率策略 | 随调度利用率动态调整 | 测试前核验各 policy 当前频率等于上限 |
| CPU 频率 | 随负载变化 | policy0 / 4 / 6：1800 / 2256 / 2304 MHz |
| 空载 t0 / 1000 µs 最大延迟 | 待 A/B 复测 | 4.171 µs |
| 空载 t0 / 250 µs 最大延迟 | 待 A/B 复测 | 4.126 µs |
| 重负载 t0 / 250 µs 最大延迟 | 待复测 | 5.174 µs，0 overrun，0 MSW |

公开参考 CSV 记录的是 `performance` 全核定频测量，`schedutil` 的对应测量值暂未随仓库发布。动态调频可能影响唤醒延迟；可在目标板保持相同软件、负载与散热条件，使用以下脚本获得两种 governor 的空载 A/B 数据：

```bash
sudo OUT_DIR=/tmp/xenomai-governor-ab DURATION=30 PERIODS="1000 250" \
  ./benchmarks/governor/run_governor_ab.sh
```

脚本会记录频率与温度，退出时恢复原始 governor。重负载对比可分别在两种 governor 下运行相同的 `benchmarks/latency/run_latency.sh` 套件。

#### 7.3 RK3588 实测性能表（LubanCat-5 V2，performance 全核定频）

测试环境：Linux `6.1.99-lbc5-xeno`（Dovetail/IRQ pipeline）+ Xenomai 3.2.9 Cobalt，`policy0=1800 MHz`、`policy4=2256 MHz`、`policy6=2304 MHz` 全部 `performance`，官方 `latency` 每项 30 s，重负载由 `benchmarks/latency/load_gen.c` 同模型负载施加：

| 配置 | min (µs) | avg (µs) | P99 (µs) | P99.9 (µs) | max (µs) | overrun | MSW |
|---|---:|---:|---:|---:|---:|---:|---:|
| 空载 t0 / 1000 µs | -2.416 | -2.089 | 2.450 | 2.450 | 4.171 | 0 | 0 |
| 空载 t0 / 250 µs | -2.707 | -2.354 | 2.750 | 2.750 | 4.126 | 0 | 0 |
| 空载 t1 / 1000 µs | -4.458 | -4.082 | 4.450 | 4.450 | -1.868 | 0 | 0 |
| 空载 t2 / 1000 µs | 0.542 | 0.769 | 1.350 | 2.050 | 2.555 | 0 | 0 |
| 重负载 t0 / 1000 µs | -2.706 | -2.041 | 2.450 | 2.450 | 2.967 | 0 | 0 |
| **重负载 t0 / 250 µs** | **-2.707** | **-2.342** | **2.750** | **2.750** | **5.174** | **0** | **0** |

- 关键参考：**250 µs 重负载最大延迟约 5.17 µs（5.174 µs），0 overrun、0 MSW**（30 s，120,000 拍）；
- Cobalt 周期 + 多轴 S 曲线 18 组全部 0 overrun、0 MSW、0 page fault；重负载最大抖动 8.050 µs、计算 WCET ≤9.333 µs；
- `performance` 下 `RTS` 的 min/avg/max 为有符号值（可能出现负值，表示提前唤醒），P99/P99.9 来自直方图绝对延迟分布；
- 完整数据见 [实测报告](benchmarks/results/rk3588-latency-reference.md)、[官方 latency CSV](benchmarks/results/rk3588-latency-reference.csv) 与 [Cobalt 周期任务 CSV](benchmarks/results/rk3588-cobalt-rt-reference.csv)；
- 温度参考：空载约 33~35 °C，官方 latency 重负载过程最高 43.461 °C（具体取决于负载与散热）。

### 8. 合规、上游致谢与许可

#### 上游致谢

- **Linux kernel 6.1.99** 与 Rockchip/LubanCat SDK 内核基线
- **Dovetail / EVL** 中断管线与上下文跟踪项目（Philippe Gerum 及贡献者）
- **Xenomai 3.2.9** 项目（Cobalt 双内核、libcobalt、Copperplate、Alchemy、RTDM、RTnet）
- **LubanCat / Embedfire** 板卡支持与文档

#### 许可

- 本仓库内核补丁及派生内核代码遵循 **GPL-2.0**（见 `LICENSE`，完整 GPL-2.0 文本）。
- 原上游 Xenomai、Linux 内核及 Dovetail 代码保留其原始版权与许可证声明；`overlay/` 中文件保留各文件原有 SPDX/版权头。
- 用户态基准脚本与文档按 GPL-2.0 发布，以便与内核补丁保持一致的合规性；如单独用于其他项目，请保留上游致谢与许可证声明。

#### 安全与脱敏边界

- 仓库内不包含任何原厂闭源软件、商业运行时、私有协议实现、证书/密钥、设备登录凭据、内网 IP、个人绝对路径或板卡镜像/二进制包。
- 所有脚本仅接受用户通过环境变量或参数传入的路径与可选网络目标，不内置任何设备地址或凭据。
- 生命周期补丁与 QEMU 测试钩子默认关闭；测试结论只适用于其明确记录的隔离环境，不应外推到具体硬件驱动或生产环境。
