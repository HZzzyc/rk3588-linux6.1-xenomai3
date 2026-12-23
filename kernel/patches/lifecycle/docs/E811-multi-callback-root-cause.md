# Stage18-E8.1.1 多 callback 并发测试机制故障分析与修正

范围：仅 AArch64 QEMU virt + GICv3 + 4 vCPU、Linux 6.1.99-lbc5-xeno、Cobalt 3.2.9、RTnet/RTpacket/RTloopback（KASAN、lockdep、Xenomai debug 启用）。未操作 RK3588 实板，未解除 H4 probe/open 禁用门，未启用 GMAC0 DMA。结论不外推到 GMAC0、IRQ、DMA 或 AXI。

## 0. 结论摘要

| 项 | 结论 |
|---|---|
| 多 callback 失败根因 | **RTloopback 结构性串行化**：`loopback_init()` 以 `rt_alloc_etherdev(0, 1)` 创建 rtlo，`dev_pool` 只有 1 个 rtskb。第一个 callback 在 barrier 内持有该 rtskb（所有权在 `dev_pool`），第二个发送在 `rtdev_xmit()` 的 `rtskb_acquire(&rtdev->dev_pool)` 失败，返回 `-ENOBUFS`(-105)，根本不会进入 `rt_stack_deliver()`，因此 hit 只能为 1。 |
| watchdog 根因 | 旧 barrier 在 sender0 的 Cobalt primary 上下文中 `cpu_relax()` 自旋，内核截止 15 s，大于 `CONFIG_XENO_OPT_WATCHDOG_TIMEOUT=4`；控制器“5 s”实际是 500 次迭代计数（实测 6.7 s），且不感知 sender1 已失败。 |
| 测试产物溯源缺陷 | 失败的 extended 运行所用 `rtpacket.ko`（`c83a8b…`，09:48 构建）是 patch 0005 版本；10:10 修改的 `af_packet.c`（skb 追踪、`e81_flush`）**从未编译**。该源码引用未导出符号 `rtdm_device_flush_fds`，modpost 失败（`logs/e811-02-…log:15`）。 |
| 修正后 QEMU 回归 | 单 callback-close **PASS（复现）**；multi **ARCH_LIMIT**（非 PASS）；ownership **PASS（限定路径）**；flush **NOT-RUN**；无 watchdog/KASAN/lockdep/Oops/panic。 |
| 多 callback 生命周期 | **不得宣称 PASS**。经 RTloopback 无法构造同一设备上的并发 callback；这是架构限制，不是测试成功。 |

## 1. 证据可得性说明

此前失败运行的完整串口日志未在 `xenomai-materials/` 或 `/tmp` 中找到（检索 `barrier_hits=`、`runaway thread`）。下文对旧运行的时间点只使用任务说明中给出的摘录：

```text
E81X sender=1 done result=-105
E81X INCONCLUSIVE barrier_hits=2 expected=3
[Xenomai] watchdog triggered on CPU #1
-- runaway thread 'e81-extended' signaled
第二个 barrier 约 19.798 s → 26.503 s
```

旧运行的 ENOBUFS 归因依据是“同一未修改的 rtdev/loopback 代码路径 + 新运行在相同交错下的直接池计数证据”，不是旧日志本身。

## 2. 线程 / CPU / 上下文 / 锁 / 引用关系（只读审计）

| 线程 | 创建方式 | CPU | 执行上下文 | 进入 barrier 时持有 |
|---|---|---|---|---|
| controller（main） | libcobalt `bootstrap.o` + `--wrap=main`，Cobalt shadow | 0 | sysfs 读写、`dprintf` 为 Linux 系统调用（secondary）；`nanosleep`/`clock_gettime` 经 cobalt.wrappers 走 Cobalt | 不进入 callback |
| sender0 | `pthread_create`（被 cobalt.wrappers 包装）→ Cobalt 线程，默认 SCHED_OTHER（weak class） | 1 (`set_cpu(id+1)`) | `rt_dev_sendto` → RTDM sendmsg（primary）→ `rt_packet_sendmsg` → `rtdev_xmit` → `rt_loopback_xmit` → `rt_stack_deliver` → `rt_packet_rcv` → barrier，**全部在 sender0 自身 OOB 上下文** | FD 引用：syscall `rtdm_fd_get` + dispatch `rt_packet_trylock()`→`rtdm_fd_lock()`（trace `refs=3`）；`rtdev_get_by_index` 设备引用；rtskb 所有权在 `rtlo->dev_pool`；**无自旋锁**（`rt_packets_lock` 已在 handler 前释放，`fdtree_lock` 已释放），IRQ 开 |
| sender1 | 同上 | 2 | 同上，但在 `rtdev.c:862` 失败返回 | 失败前持有 FD syscall 引用、设备引用；rtskb 被 `rtdev_xmit` 释放回 socket pool |
| closer | 同上 | 3 | `rt_dev_close` | 旧 multi 从未启动（停在等待 hit） |
| rtdm_fd 清理 | Cobalt 延迟清理工作 / 内联 | 任意 | final close | — |

要点：

- **callback 不经 rtnet-stack 任务**：`rt_loopback_xmit()`（`drivers/loopback.c:83`）同步调用 `rt_stack_deliver()`；callback 运行在发送者线程。
- **没有多个 callback 竞争同一 CPU**；它们竞争的是 **同一个 rtskb 补偿缓冲**（rtlo `dev_pool`，容量 1）。
- `rt_stack_deliver()` 仅两个调用者（`stack/stack_mgr.c:204` 单一 `rtnet-stack` 任务处理全局 `rx.fifo`；`drivers/loopback.c:83`）。真实网卡（含 GMAC）RX callback 本来就经单一 `rtnet-stack` 任务**串行化**；并发 callback 只可能来自 loopback，而 loopback 又被 `dev_pool=1` 限制为至多 1 个在途帧。
- 旧 release 逻辑：控制器只有在 hit 达到固定值或 500 次迭代耗尽后才写 `e81_release`；不检查 sender 是否已返回。
- watchdog 对应关系：`watchdog_handler()`（`kernel/xenomai/sched.c:114`）在 CPU 连续 4 s 停留于非 ROOT 线程时触发；线程名 `e81-extended` 为进程 comm（Cobalt 线程继承），CPU #1 = sender0。`xnthread_call_mayday()` 只能在返回用户态时生效，无法中断内核内自旋，所以 barrier 一直持续到控制器写 release。
- 旧运行后果（源码推断，日志缺失无法确认）：sender0 返回用户态后收到 SIGDEBUG，libcobalt `cobalt_sigdebug_handler()`（`lib/cobalt/internal.c:424-431`）打印后以原处置重发 SIGXCPU（默认终止），进程可能在 `param_write("e81_enable", 0)` 之前被杀，`e81_enable` 残留为 1。

## 3. 事件时序

### 3.1 旧运行（摘录 + 推断）

| t (s) | CPU | 事件 | 依据 |
|---|---|---|---|
| ≈19.798 | 1 | sender0 callback 进入 barrier（第 2 次累计 hit），开始 `cpu_relax()` 自旋，持有 dev_pool 唯一 rtskb | 摘录 |
| 稍后 | 2 | sender1 `rtdev_xmit` → `rtskb_acquire(dev_pool)` 空 → `-ENOBUFS`，`sender=1 done result=-105` | 摘录 + `rtdev.c:862-866` |
| ≈23.8（推断：hit+4 s） | 1 | Cobalt watchdog：`runaway thread 'e81-extended' signaled`；mayday 无法打断内核自旋 | 摘录 + `sched.c:130-133`；精确时间不可得 |
| 19.8→26.5 | 0 | 控制器继续 500 次轮询（每次 ~13.4 ms：10 ms 睡眠 + 两次 sysfs open/read/close + 模式切换） | 26.503−19.798=6.705 s |
| ≈26.503 | 0 | `INCONCLUSIVE barrier_hits=2 expected=3`，写 release | 摘录 |
| 之后 | 1 | barrier 退出 RELEASED；sender0 返回用户态 → SIGDEBUG | 推断 |

### 3.2 修正后运行（`logs/e811-qemu.log` 第 402–471 行）

| dmesg t (s) | CPU | 事件 |
|---|---|---|
| 19.750898 | 1 | skb id=2 `alloc_from_pool`（socket pool） |
| 19.751080 | 1 | `fd_ref_held fd=3`（trace action=6，refs=3） |
| 19.751163 | 1 | `barrier_hit=2 owner=dev_pool devpool_free=0 sockpool_free=16` |
| ctl +44 ms | 0 | `phase1 parked=1 inflight=1` |
| 19.792595 | 2 | skb id=3 `alloc_from_pool` |
| 19.792814/873 | 2 | `xmit_error_freed_by_rtdev`；`xmit_error ret=-105 dev=rtlo devpool_free=0 sockpool_free=16` |
| ctl +89 ms | 0 | `phase2 parked=0 sender1_done=1 result=-105` → `ARCH_LIMIT` |
| ctl +93 ms | 0 | `release_written` |
| 19.816143 | 1 | `barrier_exit=2 reason=RELEASED`（持有 65 ms） |
| 19.816253–665 | 1 | skb id=2 `pool_acquire` → `enqueue` → `callback_exit`；action=9/10，FD refs 3→2→1 |
| 19.824285/711 | 0 | close 清除队列：skb id=2 `purge` → `free_to_pool` |
| trace 14.683849–14.684816 | 0 | `cobalt_fd_close`，close_notify（action 6/7，`refs=-1` 为 trace 哨兵值，见 `fd.c:908,910`），`refs=0`，RTpacket action=3、action=4 各一次 |

## 4. ENOBUFS（-105）来源审计

`include/uapi/asm-generic/errno.h:88`：`ENOBUFS 105`（arm64 使用 asm-generic）。

| 候选 | 源码位置 | 结论 | 依据 |
|---|---|---|---|
| TX socket pool 耗尽 | `packet/af_packet.c` `rt_packet_sendmsg`：`alloc_rtskb(..., &sock->skb_pool)` 失败 → `-ENOBUFS` | **排除** | 失败时 `sockpool_free=16`；无 `E81 send_enobufs` 日志；skb id=3 已成功 `alloc_from_pool` |
| **设备补偿池 dev_pool 耗尽** | `stack/rtdev.c:862-866` `rtskb_acquire(rtskb, &rtdev->dev_pool)` 失败 → `-ENOBUFS`；容量来自 `drivers/loopback.c:97` `rt_alloc_etherdev(0, 1)` | **确认** | barrier_hit 时 `owner=dev_pool devpool_free=0`；xmit_error 时 `devpool_free=0`；`rtdev_xmit` 其他失败分支：无载波 → `-EAGAIN`；`rt_loopback_xmit` 恒返回 0 |
| dev_pool trylock 失败 | `rtskb.c:156` → `rtdev_pool_trylock()`=`rtdev_reference()` | 排除 | 仅在 loopback 模块卸载时失败；本运行无模块卸载，且池计数直接为 0 |
| RX socket pool 耗尽 | `rt_packet_rcv` `rtskb_acquire(skb, &sock->skb_pool)` 失败 | 排除（且非 sender 返回值来源） | 该路径丢包并返回 0，不向发送者返回 ENOBUFS；sender1 从未进入 callback |
| callback 被 barrier 阻塞导致资源无法回收 | dev_pool 槽位要到 barrier 之后 `rt_packet_rcv` 的 RX `rtskb_acquire` 才归还 | **确认为机制** | barrier_exit 后立即 `pool_acquire`；release 前 devpool_free 恒为 0 |
| 队列积压 | `sock->incoming` 无长度上限返回 ENOBUFS 的路径 | 排除 | 队列最多 1 帧（purge 1 帧） |
| RX FIFO 满 | `stack_mgr.c:113` `rtnetif_rx` | 排除 | loopback 不经 `rtnetif_rx` |

## 5. 同步机制修正设计

| 要求 | 设计 / 实现 |
|---|---|
| 1 不依赖无限 busy-wait | barrier 改为有界睡眠轮询：`rtdm_task_sleep(1 ms)`，CPU 在两次轮询之间回到 Linux；非 Cobalt primary 任务上下文（含 IRQ）不驻留，计 `SKIPPED_CONTEXT` |
| 2 不关闭 watchdog | watchdog 未改动（仍为 4 s）；内核安全截止从 15 s 降到 2 s（< 4 s） |
| 3 sender 失败不得无限等待 | `wait_parked()` 同时监视 `e81_inflight` 与 sender 完成标志；sender 先返回即结束等待 |
| 4 控制线程独立解除 | 唯一 release 路径，无论 hit 数量；随后等待 `inflight==0`（3 s，大于内核 2 s 截止）；仍未排空则写 `e81_enable=0` 再 join |
| 5 callback 任何退出都释放引用 | barrier 只返回，不改变 FD/skb 所有权；`RELEASED/DISABLED/TIMEOUT/INTERRUPTED` 均经同一路径回到 `rt_packet_rcv` 继续正常处理，dispatch 调 `rt_packet_unlock()`；新增 `e81_inflight/exits/timeouts/skipped` 计数 |
| 6 并发不可达时明确报告 | multi 先让 callback0 驻留，再启动 sender1；sender1 返回 `-ENOBUFS` 且未驻留 → 退出码 40 `ARCH_LIMIT`；`xmit_error`/`barrier_hit` 打印两池空闲数作为直接证据 |
| 7 不以加长超时掩盖 | 所有超时缩短；控制器单一 CLOCK_MONOTONIC 预算 1.5 s，早于内核 2 s；内核 `TIMEOUT` 一律判 FAIL（模型用例“控制器饥饿 3 s”验证） |
| 8 失败后可恢复 | `init` 在每个 E81 子进程结束后（含被信号杀死）于 in-band 执行 `e81_recover()`：`e81_enable=0`、release+1、等待 `inflight==0` 并打印全部计数 |

附带修复：

- 移除 `e81_flush`（未导出符号导致模块无法链接）；flush 记为 NOT-RUN，不修改 RTDM core 导出表。
- `rtdev_xmit()` 失败时补记追踪终止事件 `xmit_error_freed_by_rtdev`，避免追踪槽残留导致后续同指针分配误报 `track_errors`（仅比较指针，不解引用）。

未改动：RTnet/RTpacket 生产所有权协议、`rtdev.c`、`loopback.c`、RTDM core、Image。全部改动位于 `CONFIG_XENO_DRIVERS_NET_RTPACKET_E81_TEST`（Kconfig 默认 n）或测试程序中。

未采取的方案：增大 rtlo `dev_pool` 以“制造”并发。这会修改 RTloopback 驱动，并制造真实 GMAC 路径（单一 rtnet-stack 任务）不存在的同设备并发 callback，不符合架构。

## 6. 验证

| 步骤 | 结果 | 日志 |
|---|---|---|
| 10:10 原样源码全模块构建 | FAIL：`rtdm_device_flush_fds` undefined | `logs/e811-02-modules-build-uncompiled-1010-source.log` |
| （单模块构建尝试，无效方法） | 单模块 modpost 看不到 rtnet 符号，不作结论 | `logs/e811-01-…log` |
| 修正后全模块构建 | PASS，0 编译警告；仅 `rtpacket.ko` 重新链接 | `logs/e811-03-modules-build.log` |
| checkpatch（0008） | 0 error，1 warning（patch 无提交说明，非代码问题） | `logs/e811-04-checkpatch.log` |
| 交叉 `-Wall -Wextra` 语法检查、`bash -n` | PASS | `logs/e811-05-static-checks.log` |
| 主机同步模型 ×3 | PASS（旧逻辑复现 INCONCLUSIVE+watchdog；新逻辑 ARCH_LIMIT/PASS 候选/INCONCLUSIVE/FAIL(TIMEOUT) 均在预算内、无 watchdog、全部排空）。模型绝对时间受主机 nanosleep 粒度影响，仅作定性判断 | `logs/e811-06-model.log` |
| 新 staging（独立目录）304 个模块对比 | 仅 `rtpacket.ko` 不同 | `logs/e811-07-modules-install.log` |
| initramfs | `e81-barrier-close` 二进制与 PASS 版本逐字节一致（`e4ad7d…`） | `audit/e811-initramfs-sha256.txt` |
| QEMU 受控回归 ×1 | 见下 | `logs/e811-qemu.log`，命令 `logs/e811-run-command.txt` |

QEMU 结果（Image `b22327…` 未变，`initcall_blacklist=rockchip_drm_init`）：

- single：`E81 test_exit status=0 send=64 close=0`，barrier 持有 75 ms，RELEASED。
- multi：`status=40 verdict=ARCH_LIMIT hits=1 exits=1 timeouts=0 skipped=0 inflight=0 track_delta=0 send0=64 send1=-105 close=0`；FD `refs=0`，final close action=3/4 各一次；queued skb 由 close purge 释放。
- ownership：`sent=64 peek=64 recv=64 queued=64 close=0 track_errors=0`。
- 每次 recover：`enable=0 inflight=0 timeouts=0 skipped=0 track_errors=0`；`E81 suite_done`。
- 扫描（`logs/e811-09-log-scan.txt`）：watchdog、runaway、KASAN、BUG、Oops、panic、WARNING、lockdep 报告、TIMEOUT、INTERRUPTED、SKIPPED_CONTEXT 均为 0（唯一 “lockdep” 为启动横幅）。
- QEMU 进程以 `timeout 240s` 结束（rc=124），预期行为：init 在 `suite_done` 后 `pause()`。

停止条件均未触发。

## 7. 已知限制

- 多 callback **并发**生命周期仍未测试（ARCH_LIMIT）。同一设备真实 RX 经单一 rtnet-stack 任务串行，GMAC 路径与 loopback 路径不同；本结果不代表 rtnet-stack 任务上下文中的 close/callback 交错已验证。
- flush（`rtdm_device_flush_fds` 经 sysfs 触发）NOT-RUN；E8 已有的模块卸载 flush 证据不受影响。
- barrier 的睡眠等待改变了 callback 驻留期间 CPU 1 的调度形态（不再饿死 Linux）；单 callback 结论与旧自旋版本的交错语义相同（持有同样的引用和所有权），但不是逐字节相同的内核代码。
- 用户态 `sender=… t_ms=` 打印的是绝对单调时间，phase 行才是相对 t0 的时间（仅影响阅读）。
- 每个场景只运行一次 QEMU，未做重复次数统计。
