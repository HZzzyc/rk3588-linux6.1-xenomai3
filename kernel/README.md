# 内核补丁与配置（Linux 6.1.99 + Dovetail + Xenomai 3.2.9 Cobalt）

本目录包含在 Embedfire LubanCat-5 V2（RK3588）上验证过的 Linux 6.1.99 实时内核改造。

## 基线

- 基线源码：Rockchip / LubanCat SDK `kernel-6.1`
- 基线提交：`1bc19c520831b6d0ca7d7afb4639189a2064e9bc`
- 内核版本：`6.1.99`，`CONFIG_LOCALVERSION="-lbc5-xeno"`
- 目标架构：`arm64`（RK3588，LubanCat-5 V2）
- 默认设备树：`arch/arm64/boot/dts/rockchip/rk3588-lubancat-5-v2.dts`

## 目录说明

```text
kernel/
├── README.md
├── patches/
│   ├── 0001-xenomai-3.2.9-dovetail-rk3588.patch      # 主补丁（完整可复现）
│   ├── optional/
│   │   └── 0001-rk3588-lubancat-5-v2-gmac0-rtnet-isolation.patch
│   └── lifecycle/
│       ├── README.md                                  # 关闭生命周期加固历史补丁说明
│       ├── 0001-...patch ~ 0010-...patch
│       └── docs/                                      # 审计与回归说明
├── overlay/                                           # 所有新增/修改文件（按原相对路径）
└── configs/
    ├── rk3588_lubancat5_v2_xenomai_defconfig          # savedefconfig 精简配置
    ├── rk3588_lubancat5_v2_xenomai.config             # 完整 .config 参考
    └── README.md
```

## 主补丁内容概览

主补丁 `patches/0001-xenomai-3.2.9-dovetail-rk3588.patch` 由基线提交与验证源码树对比生成，包含：

- **261 个已跟踪文件的修改**与 **633 个新增未跟踪源码文件**，共 894 个文件；
- Dovetail 中断管线核心：`kernel/irq/pipeline.c`、`kernel/dovetail.c`、`include/dovetail/`、`include/linux/irq_pipeline.h`、`include/linux/irqstage.h`、`arch/arm64/include/dovetail/`、`arch/arm64/kernel/irq_pipeline.c` 等；
- ARM64 入口、异常、信号、VDSO、调度与上下文跟踪适配；
- xenomai 3.2.9 Cobalt 内核代码：`kernel/xenomai/`、`drivers/xenomai/`、`include/xenomai/`、`arch/arm64/xenomai/`、`include/trace/events/cobalt-*.h`；
- 时钟源/clockevents、tick、DMA、串口、regmap、PCIe 等 `IRQ_PIPELINE` 适配；
- Rockchip 平台 OOB 中断适配：
  - `drivers/irqchip/irq-gic-v3.c` / `irq-gic.c`：GICv3/GIC chip 标志 `IRQCHIP_PIPELINE_SAFE`；
  - `drivers/gpio/gpio-rockchip.c`：GPIO v2 的 `IRQCHIP_PIPELINE_SAFE`；
  - `drivers/pinctrl/pinctrl-rockchip.h` 与 `drivers/base/regmap/regmap-irq.c` 相关中断管线适配；
  - `drivers/pci/controller/dwc/pcie-dw-rockchip.c`：`hard_spinlock_t` 与 legacy INTx `IRQCHIP_PIPELINE_SAFE`；
- RTDM / RTnet 并发关闭生命周期加固（见 `patches/lifecycle/README.md`）：一次性 `close_notify`、`RT_SOCKET_CLOSING` 关闭唤醒/排空、回调 trace、以及默认关闭的 QEMU 测试钩子（`CONFIG_XENO_DRIVERS_NET_RTPACKET_E81_TEST=n`）。

> 说明：验证源码树根目录下的 `stage18-e36/` 为临时构建目录，不属于内核源码改动，未纳入补丁与 `overlay/`。

## 设备树策略（重要）

- **默认主补丁不修改 DTS**：`rk3588-lubancat-5-v2.dts` 中 GMAC0 与 GMAC1 均保持 Linux 内核的 STMMAC 驱动归属，普通 Xenomai 用户刷入后不会丢失 Linux 网口。
- 仅当使用树外 RTnet 网卡驱动实验时，才可选择应用 `patches/optional/0001-rk3588-lubancat-5-v2-gmac0-rtnet-isolation.patch`。该可选补丁把 GMAC0 的 compatible 改为 `xenomai,rk3588-gmac0-rt-stmmac`，避免 Linux STMMAC 绑定 GMAC0；GMAC1 保持 Linux 管理网口。

## 补丁应用与编译

根目录 `scripts/` 提供了一键脚本：

```bash
# 干跑检查（不修改内核源码）
KERNEL_SRC=/path/to/kernel-6.1 ./scripts/apply_patches.sh --check

# 应用主补丁（可选加 --with-optional-dts）
KERNEL_SRC=/path/to/kernel-6.1 ./scripts/apply_patches.sh

# 编译内核 Image 与 modules
SDK_ROOT=/path/to/sdk \
KERNEL_SRC=/path/to/kernel-6.1 \
CROSS_COMPILE=aarch64-linux-gnu- \
./scripts/build_kernel.sh
```

主补丁可直接在基线提交上以 `git apply` 或 `patch -p1` 应用；`overlay/` 是便于在 GitHub 网页逐个浏览改动的源码镜像（只包含修改/新增文件，不是完整内核树）。

## 关键内核配置

完整配置见 `configs/rk3588_lubancat5_v2_xenomai.config`，精简可复现配置见 `configs/rk3588_lubancat5_v2_xenomai_defconfig`。关键项：

| 配置项 | 值 | 说明 |
|---|---|---|
| `CONFIG_DOVETAIL` | `y` | Dovetail 中断管线与上下文跟踪 |
| `CONFIG_IRQ_PIPELINE` | `y` | 中断管线（IRQ pipeline） |
| `CONFIG_DOVETAIL_LEGACY_SYSCALL_RANGE` | `y` | Dovetail 兼容系统调用号范围 |
| `CONFIG_XENOMAI` | `y` | Xenomai/Cobalt 内核支持 |
| `CONFIG_XENO_DRIVERS_NET` | `m` | RTnet 协议栈模块 |
| `CONFIG_XENO_DRIVERS_NET_RTPACKET` | `m` | RTpacket 原始帧套接字模块 |
| `CONFIG_XENO_DRIVERS_NET_RTPACKET_E81_TEST` | 未设置 | 测试钩子仅在隔离 QEMU 回归中启用 |
| `CONFIG_PREEMPT_VOLUNTARY` | `y` | 与 Dovetail/IRQ pipeline 配合使用 |
| `CONFIG_PREEMPT_RT` | **禁止同时启用** | Dovetail/IRQ pipeline 与 RT patch 不叠加 |
| `CONFIG_PREEMPT` | 未设置 | 非抢占式内核 |
| `CONFIG_SMP` | `y` | 多核与 Cobalt SMP |
| `CONFIG_LOCALVERSION` | `"-lbc5-xeno"` | 生成 `6.1.99-lbc5-xeno` |
| `CONFIG_DEBUG_FS` | `y` | 便于调试与诊断 |
| `CONFIG_MODULE_FORCE_UNLOAD` | 未设置 | 禁止强制卸载，避免绕过模块引用生命周期 |
| `CONFIG_MODVERSIONS` | 未设置 | 与验证环境保持一致 |

### 构建注意事项

1. 必须使用基线提交 `1bc19c520831b6d0ca7d7afb4639189a2064e9bc` 的 `kernel-6.1`，主补丁按该基线上下文生成。
2. 不能同时打开 `CONFIG_PREEMPT_RT`；`CONFIG_IRQ_PIPELINE` 与 `CONFIG_DOVETAIL` 必须为 `y`。
3. 首次应用补丁后运行 `make ARCH=arm64 olddefconfig`，确认上述关键项未被重新生成覆盖。
4. 构建脚本支持树外输出（`O=`），不会编写原始内核源码树。
