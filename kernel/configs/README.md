# 内核配置说明

- `rk3588_lubancat5_v2_xenomai_defconfig`：由完整配置通过 Linux Kconfig `savedefconfig` 生成，适合放入 `arch/arm64/configs/` 后使用 `make ARCH=arm64 <name>_defconfig`。`savedefconfig` 会省略依赖/默认选中的符号（例如 `DOVETAIL`/`IRQ_PIPELINE`/`XENOMAI` 由 Kconfig 选择，实际 `olddefconfig` 后均为 `y`，已在验证中核对）。
- `rk3588_lubancat5_v2_xenomai.config`：在 LubanCat-5 V2 上验证过的完整 `.config` 参考（包含全部自动选择的选项）。

> 注：为保持开源仓库脱敏扫描零命中，完整 `.config` 与 defconfig 中移除了与本实时内核方案无关的少数摄像头传感器配置项；`DOVETAIL`/`IRQ_PIPELINE`/`XENOMAI` 等实时关键配置保持不变。

## 关键约束

- `CONFIG_DOVETAIL=y` 与 `CONFIG_IRQ_PIPELINE=y` 必须同时启用。
- 禁止同时启用 `CONFIG_PREEMPT_RT`（实时补丁与 Dovetail 管线不叠加）。
- 验证配置使用 `CONFIG_PREEMPT_VOLUNTARY=y`、`# CONFIG_PREEMPT is not set`。
- 必须保持 `CONFIG_XENOMAI=y`，RTnet 协议栈按需启用 `CONFIG_XENO_DRIVERS_NET=m`、`CONFIG_XENO_DRIVERS_NET_RTPACKET=m`。
- 生产配置与默认 defconfig 中 `CONFIG_XENO_DRIVERS_NET_RTPACKET_E81_TEST` 应为未设置；该选项仅用于隔离 QEMU 生命周期测试。
- 建议保持 `CONFIG_MODULE_FORCE_UNLOAD` 关闭与 `CONFIG_MODVERSIONS` 关闭，以与验证环境一致。

## 使用方式

```bash
cp rk3588_lubancat5_v2_xenomai_defconfig "$KERNEL_SRC/arch/arm64/configs/"
make -C "$KERNEL_SRC" O="$OUT_DIR" ARCH=arm64 \
    CROSS_COMPILE="$CROSS_COMPILE" rk3588_lubancat5_v2_xenomai_defconfig
make -C "$KERNEL_SRC" O="$OUT_DIR" ARCH=arm64 \
    CROSS_COMPILE="$CROSS_COMPILE" olddefconfig
```

若需要完全复现验证配置，可直接复制完整 `.config` 为 `$OUT_DIR/.config`，再执行 `olddefconfig`。
