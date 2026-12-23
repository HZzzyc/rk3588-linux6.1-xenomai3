# Stage18-E8：RTpacket 关闭并发与注销生命周期回归验证报告

## 结论摘要

E8 在独立副本中复用 E7 的 AArch64 Cobalt QEMU 环境、RTDM core 和 RTpacket 关闭修复。运行态验证证明，受测 close、阻塞 recv、task-exit 及 RTpacket 模块注销路径能够完成；但尚未证明 callback 已取得 FD 引用、尚未入队时与 close 精确重叠的最坏交错，也没有验证硬件迟到 IRQ、DMA 或 AXI drain。Socket 局部结果不等于设备级 `SOFTWARE_QUIESCED`。

测试期间未修改 RTDM/RTpacket 所有权行为；内核唯一 E8 源码增量是 RTpacket callback trace。测试 harness 修正只保证长时间 close suite 结束后继续执行 packet regression。E7 历史目录未改。

## 基线与构建

- 目标：Linux `6.1.99-lbc5-xeno`、AArch64、GCC 10.3.1、Xenomai/Cobalt 3.2.9。
- QEMU：`virt` + GICv3 + TCG，多核；使用 `initcall_blacklist=rockchip_drm_init` 避免 QEMU virt 执行 RK 平台专用 SIP/SMC 初始化。
- E8 Image 和 RTnet/RTpacket/loopback/test 模块已在 E8 本阶段完整构建；build 编号为 `#7`，`CONFIG_KASAN=y`、`CONFIG_LOCKDEP=y`、`CONFIG_PROVE_LOCKING=y`，`CONFIG_MODVERSIONS=n`。
- E8 重跑只修改 init 和 initramfs 打包脚本后重建 initramfs，未改变内核或模块源码，故可复用 E8 本阶段构建结果，不使用 E7 旧 Image 作为 E8 代码构建证明。
- 模块日志、配置与构建证据：`logs/03-build.log`、`logs/04-modules-install.log`、`config/qemu-virt-no-rockchip-drm.config`。

## E7 close-notify 审计

`rtdm_fd_close()` 通过 `__fd_close()` 从 FD tree 移除 descriptor，在 `fdtree_lock` 下将 `close_notified` 置位，然后释放该锁调用 `close_notify`，最后释放 FD 的基础引用。通知至多一次由该状态位保护；最终 `.close` 仍由 FD 引用归零路径调度。设备注销先禁止新连接、调用 `rtdm_device_flush_fds()`，再等待设备引用归零。

RTpacket close_notify 在 `param_lock` 下置 `RT_SOCKET_CLOSING`、从 packet handler 列表解绑并读取等待者数，释放锁后唤醒这些 waiter。recv operation 持有 FD operation 引用；callback 在 packet dispatch 的 trylock/unlock 期间持有 FD 引用。最终 close 只有在这些引用释放后才能 purge incoming queue 并清理 socket pool/semaphore/context。trace 增量插桩不改变这些规则。

运行时通知事件为 207 对 begin/end，未观察到重复通知；FD trace 记录 215 个 final-close 事件，trace buffer 报告 `3458/3458`，没有丢事件。事件总数包含多类 RTDM 测试和 flush，不能简单将通知数与所有 FD close 数等同。

## 测试结果

完整 guest 日志：`logs/e8-rerun-qemu.log`。

| 测试 | 结果 |
|---|---|
| 单 waiter 无限 recv 后 close | 1/1 waiter 返回，close 完成 |
| 双 waiter 无限 recv 后 close | 2/2 waiter 返回，close 完成 |
| 同一 FD 两个线程 close | 100 对中每对恰好一个 close 成功 |
| timeout 与 close 竞争 | 50 轮 close 成功，recv 全部在观测到的时序下返回 `-ETIMEDOUT` |
| send/enqueue 与 close 竞争 | 50 个 socket x 8 次发送；34 次成功，366 次 `-EBADF`，unexpected=0 |
| 正常 RTloopback EtherCAT 帧 | 64-byte 0x88a4 帧发送、接收成功 |
| task-exit cleanup | 子进程持有 RTpacket FD 退出，状态 0，清理 trace 存在 |
| 活动 FD 下 RTpacket module exit / device flush | 两个无限 recv waiter 均返回 `-EBADF`；关闭 FD 后 `delete_module` 返回 0；通知 waiter 值为 2 |
| KASAN / lockdep | 正常测试日志中未发现 `BUG`、KASAN 报告、lockdep warning 或 panic |

第一次 rerun 使用了缺少 `initcall_blacklist=rockchip_drm_init` 的默认参数，在测试启动前进入 RK SIP/SMC 路径并因 QEMU virt 不支持该调用而 Oops。该轮没有测试结果；随后使用 E7 成功环境的启动参数完整重跑。原有日志保留供追溯。

## callback 与关闭竞争边界

trace 捕获 36 个完整 RTpacket callback 链：trylock/FD 引用获取、handler 进入、incoming queue 入队、unlock/FD 引用释放；本轮 `closing-drop` 为 0。发送线程与 close 的高重复竞争覆盖了两者并发发生，但测试没有在 callback 已持有引用、尚未入队的位置设置确定性停顿，也不能将复用的用户 FD 数值唯一映射到所有并发 trace。因此只能判 `CALLBACK_CLOSE_RACE=PARTIAL`，不能说迟到 callback-after-close 已经被强制触发并验证。

未测试或未闭环项：队列满、每个 skb identity 与释放动作的逐项配对、close 后人工注入迟到 callback、资源释放失败注入、真实 GMAC IRQ 与 DMA completion。close purge trace 记录 32 次各清理 1-2 个队列包，但不提供 skb identity。相关状态见 `audit/test-matrix.csv` 和 `audit/go-no-go.md`。

## ABI 与补丁

E7 在 `rtdm_fd_ops` 尾部增加 `close_notify`，对按字段指定初始化的源码驱动兼容，但不是旧二进制 ABI 兼容。E8 基于完整 E8 内核/模块构建；`audit/rtdm-driver-abi.csv` 列出本树 RTDM ops 初始化位置。`CONFIG_MODVERSIONS=n`，禁止将旧 RTDM 二进制模块与 E7/E8 core 混装。E8 无新增公共 ABI 变更。

- `patches/0001`、`0002`：E7 close-notify 和 RTpacket close-wakeup 基线补丁。
- `patches/0003`：E8 packet handler trace instrumentation。
- `patches/0004`：测试 init 等待修正及独立 hash/log 输出路径。
- `build/replay-e7-final/`：E7 最终文件上的增量补丁重放副本；应用后 `cmp` 与 E8 文件一致。

SHA256 位于 `audit/e8-rerun-initramfs-sha256.txt` 与本阶段最终清单。

## 验收判断

- `CLOSE_NOTIFY_ONCE`：PASS（207 次已观测通知各有 begin/end）。
- `TIMEOUT_CLOSE_RACE`：PASS（限于 50 轮观察到的时序）。
- `ENQUEUE_CLOSE_RACE`：PASS（限于 loopback 测试流量；无 deterministic in-flight 窗口）。
- `CALLBACK_CLOSE_RACE`：PARTIAL。
- `TASK_EXIT_CLEANUP`：PASS（受测 Cobalt child-exit 路径）。
- `DEVICE_FLUSH`：PASS（受测 RTpacket module-exit 与双 waiter 路径）。
- `FD_REF_DRAIN`：PASS（观测路径）；不能外推所有模块和异步 callback。
- `SOCKET_QUEUE_DRAIN`：PARTIAL（trace 观察到 32 次 close purge、每次 1-2 个队列包；缺少 skb identity/free 逐项配对，队列满未测）。
- `LATE_CALLBACK_SAFE`：UNKNOWN。
- `SOFTWARE_QUIESCED`：UNKNOWN。
- `IRQ_QUIESCED`、`DMA_STOP_CONFIRMED`、`AXI_DRAIN_CONFIRMED`：UNKNOWN。
- `BOARD_DEPLOYMENT_GO`：NO-GO；H4 GMAC0 probe/open 禁用门保持。

## 下一步

继续最小 EtherCAT RX/TX 软件生命周期验证前，应先增加可控 callback barrier：在 FD 引用获取后、handler 入队前暂停，触发 close/flush，再释放 callback，并检查 final close 顺序、closing-drop 路径及 skb 释放次数。之后再测队列饱和和未读队列排空。只有这些软件路径有可重复证据后，才能评估后续独立 GMAC 集成准备；本阶段结果不授权实板驱动加载、真实 DMA 或部署。
