# RTDM / RTnet 并发关闭生命周期加固补丁集

本目录保存历史上针对 RTDM/RTnet 并发关闭与设备注销生命周期的独立补丁集及审计说明。

## 背景

在主补丁之前的隔离 QEMU（AArch64 virt + GICv3，RTloopback）验证中，针对 RTpacket socket 关闭与迟到回调、阻塞接收、任务退出及模块注销路径，按阶段迭代了以下改动：

| 阶段 | 补丁 | 作用 |
|---|---|---|
| E7 | `0001-rtdm-fd-close-notify-and-tracing.patch` | 为 RTDM FD 引入一次性 `close_notify` 回调与 close/trace 事件，保证 close 通知至多一次，最终 `.close` 仍由 FD 引用归零触发 |
| E8 | `0002-rtpacket-close-wakeup-and-drain.patch` | RTpacket `RT_SOCKET_CLOSING` 标记、关闭时唤醒等待者与队列排空，避免关闭后继续入队 |
| E8 | `0003-e8-rtnet-callback-tracing.patch` | RTnet 回调入口/关闭丢弃路径的 trace 插桩 |
| E8 | `0004-e8-test-harness-rerun.patch` | QEMU 测试 harness 等待逻辑修正（仅测试脚本/测试源） |
| E8.1 | `0005-e81-callback-barrier.patch` | 受控单 callback-close 交错测试的 barrier 钩子（由 `CONFIG_XENO_DRIVERS_NET_RTPACKET_E81_TEST` 保护） |
| E8.1 | `0006-e81-test-config.patch` | 增加默认 `n` 的测试 Kconfig 选项 |
| E8.1 | `0007-e81-uncompiled-skb-tracking-and-flush-1010.patch` | skb 追踪与诊断（测试钩子，部分构建失败的历史尝试保留作审计） |
| E8.1 | `0008-e811-barrier-sleeping-wait-pool-diagnostics.patch` | 将 barrier 等待改为可睡眠等待并补充诊断；记录未导出的 flush 钩子限制 |
| E8.1 | `0009-e811-test-controller-recovery-and-model.patch` | 测试控制器恢复逻辑与同步模型（仅测试代码） |
| E8.1 | `0010-e811-af_packet-cumulative-vs-e8.patch` | 相对 E8 的 af_packet 累积测试追踪增量 |
| E8.2 | `tests/e82/e82-smoke.c`、`e82-ctl.c`、`init-e82.c`、`init-e82c.c`（测试源） | 基于 rt_rxtest 单帧注入与 `rtnet-stack` 上下文的受控单 callback-close 复现；生产行为沿用上述累计 RTpacket 关闭加固，测试源保存在 `tests/e82/` |

## 与主补丁的关系

- 主补丁 `../0001-xenomai-3.2.9-dovetail-rk3588.patch` 已经包含生产路径的关闭生命周期加固（`kernel/xenomai/rtdm/fd.c` 的 `close_notified`/`close_notify`、`drivers/xenomai/net/stack/socket.c` 与 `packet/af_packet.c` 的 `RT_SOCKET_CLOSING` 处理），以及默认关闭的 E8.1 测试钩子。
- 本目录补丁按历史 Xenomai 源码布局（`kernel/cobalt/...`、`include/cobalt/...`、`tests/...`、`build/...`）保存，用于审计和复用生命周期修复思路，**不直接作为主内核树顺序补丁应用**；部分补丁属于测试 harness/历史尝试，不应视为生产必选补丁。
- 各补丁内容按阶段顺序有依赖关系，且 E8.1 部分补丁仅针对隔离 QEMU 验证环境。

## 验证边界与结论

详见 `docs/` 中的审计与回归报告。已知结论的准确范围：

- 单 callback 已持有 FD 引用且尚未入队时与 close 的受控交错：在隔离 QEMU 中 PASS（限定路径）。
- 多 callback 并发：RTloopback 结构上只有一个 rtskb，无法在同一设备构造并发 callback，结果为 `ARCH_LIMIT`，不宣称 PASS。
- 设备 flush 钩子：因依赖未导出符号，相关测试为 `NOT-RUN`；不能宣称设备级安全。
- 硬件迟到 IRQ、真实 DMA 或总线排空行为不在这些 QEMU 验证范围内，需在具体驱动和硬件平台上单独验证。

## 适用条件

- 仅用于理解与复核 RTDM/RTnet 关闭协议、引用生命周期与 QEMU 回归方法。
- 把 E7/E8 生产修复移植到其他 Xenomai 源码树时，应逐条审阅并适配路径与配置，保留默认关闭的测试钩子。
