# Stage18-E8.1 最小 callback-close 验证报告

> 更新（2026-11-22）：以下 QEMU panic 是未带 blacklist 参数的历史失败，原始日志保留。随后使用 `initcall_blacklist=rockchip_drm_init` 完整重跑并命中目标交错，单 callback-close 为 PASS；成功证据见 `E81-callback-close-pass.md` 和 `logs/e81-blacklist-qemu.log`。下方历史 Go/No-Go 表记录首次尝试的停止点，不代表最新单场景结果。

## 范围

本轮仅验证 AArch64 QEMU 中单个 RTpacket callback 与 socket close 的受控交错。E7/E8 历史成果不改动。设备 flush/unregister、多 callback、pool 耗尽、队列积压、`MSG_PEEK` 和逐 skb 唯一所有权追踪不属于本轮最小验证，状态为 NOT-RUN。H4 probe/open 禁用门保持原状；未使用 RK3588 GMAC0、真实 IRQ、DMA 或 AXI。

## 构建来源

E8.1 独立源码在 `src/kernel`，独立输出在 `output/kernel-o`。构建前 `source` 和生成 Makefile 指向 E8，已修正为 E8.1。staging 中的 `source` 和 `build` 链接亦已修正。构建脚本显式使用 `make -C "$src" O="$out"`。`.config` 含 `CONFIG_XENO_DRIVERS_NET_RTPACKET_E81_TEST=y`，生产默认值为 `n`。E8.1 可用空间约 14 GiB，独立输出原占约 2.7 GiB，故在现有 E8.1 目录内重编译，不创建完整新副本、不覆盖 E8。

完整 `Image modules` 编译及 `modules_install` 成功，见 `logs/01-olddefconfig.log` 至 `05-artifacts.log`。新 `af_packet.o` 的 `.cmd` 源码路径全部为 `stage18-e8.1`，对象含 barrier 字符串及 `e81_source` 标记。RTpacket 模块的 `.cmd` 无 E8 路径，`modinfo` 显示 `e81_source=stage18-e8.1`，`vermagic=6.1.99-lbc5-xeno SMP mod_unload aarch64`。构建目录、staging 和新 initramfs 内的 RTpacket 模块 SHA256 相同；完整值见 `audit/e81-sha256.txt`。

E8 基线 `af_packet.c` SHA256：`877412927157cbf95dd04441c66998d6ab422f9ce2043d0adac5e07e06e1c458`；E8 Image：`b51965ee28116e0b48a1a5b4ae87e4221a1d0fcd8708c6364395e093ec869e91`；E8 RTpacket 模块：`0c321552cf578ab798cb2ed3ef6305bc5068ddaa08e5af865668540a6e4cbf2f`。本次未向 E8/E7 写入。

## barrier 与时序判据

锁链详见 `E81-barrier-lock-audit.md`。测试模块参数为 `e81_enable`、`e81_hits`、`e81_release`。控制线程只在读取 hit 增量、启动 close 线程并从 `cobalt_fd_close` trace 观察到内核 close 后写 release。barrier 退出必须为 `RELEASED`；`TIMEOUT` 或 `DISABLED` 不算 PASS。随后必须观察 `callback_exit`、FD 引用 `action=2 refs=0` 和 RTpacket `action=4` final close。测试程序与 sender、close 分别请求 vCPU 0、1、2，并记录实际 CPU。

内核日志必须无 panic、KASAN 和 lockdep 告警。若任一目标事件缺失或次序不符，测试为 INCONCLUSIVE 或 FAIL，不能按睡眠时间推断竞争。

## 补丁与复放

`patches/0005-e81-callback-barrier.patch` 和 `0006-e81-test-config.patch` 以 E8 文件为基线。在 `/tmp/e81-patch-check` 复制两份 E8 文件并执行 `patch -p1`，复放结果与 E8.1 对应源码 `cmp` 一致。测试程序和构建脚本为 E8.1 本地新增/修改，未写入 E8。

## 实际 QEMU 结果与停止原因

QEMU 命令使用 `staging/Image` 和新生成的 `rootfs/e81-initramfs.cpio.gz`，模块文件已核对为上述 E8.1 SHA256。完整串口日志为 `logs/e81-minimal-qemu.log`。guest 在约 16.25 秒、`/init` 执行前于 `__arm_smccc_smc+0x10` 出现 undefined instruction，调用链为 `rockchip_drm_init → rockchip_gem_get_ddr_info → sip_smc_get_dram_map → __arm_smccc_smc`；约 16.40 秒发生 `Kernel panic - not syncing: Attempted to kill init!`。没有 `E81 barrier_hit`、close、callback 或最终引用事件，故并发测试 **NOT-RUN**，绝不判 PASS。该次启动为 **FAIL**。

本次 `config/qemu-virt.config` 含 `CONFIG_DRM_ROCKCHIP=y`，而现有 `config/qemu-virt-no-rockchip-drm.config` 禁用该选项。崩溃链与这项配置一致；这是定位线索，不足以证明唯一根因。按本阶段 panic 停止条件，未修改配置重试，也未继续任何 guest 测试。日志没有提供 callback 生命周期的 KASAN/lockdep 结论，因为测试未进入 callback。

## Go/No-Go

| 项目 | 状态 | 判定 |
| --- | --- | --- |
| E8.1 构建入口独立 | PASS | source、Makefile、staging 链接已指向 E8.1 |
| barrier 锁链审计 | PASS | callback 入口无 close 必需锁，FD 引用已取得 |
| E8.1 实际编译与版本证明 | PASS | 新对象、Image、模块及 initramfs 哈希与路径已核查 |
| QEMU 启动 | FAIL | `/init` 前 Rockchip DRM SMC 路径 Oops、panic |
| QEMU callback-close 时序 | NOT-RUN | 未出现 barrier hit；模块未加载；panic 停止条件触发 |
| callback 路径 KASAN / lockdep | UNKNOWN | 未进入目标路径，无有效结论 |
| skb 完整生命周期 | NOT-RUN | 超出本轮最小场景 |
| RK3588 GMAC0 / IRQ / DMA / AXI 安全 | NOT-RUN | 不得由 QEMU 推断 |

本轮总体 **NO-GO**；停止在 QEMU 启动失败，不能声称 RTpacket callback-close 生命周期通过。

即使 QEMU 中的 RTpacket 生命周期通过，也不等于 RK3588 GMAC0、IRQ、DMA 或 AXI 安全通过。
