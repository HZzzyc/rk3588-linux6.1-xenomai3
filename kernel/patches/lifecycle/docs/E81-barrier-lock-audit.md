# E8.1 callback barrier 锁与引用审计

## 入口与引用

`rt_packet_rcv()` 仅作为 RTpacket 的 `packet_type.handler` 安装于 `rt_packet_bind()` 和 `rt_packet_socket()`；两个实际调用点均位于 `rt_stack_deliver()`，分别处理 `ETH_P_ALL` 和协议哈希列表。两条分支都先在 `rt_packets_lock` 内调用 `pt->trylock()`，即 `rt_packet_trylock()`。后者调用 `rtdm_fd_lock()`，在 `fdtree_lock` 内确认 `refs != 0` 并递增引用。`rt_stack_deliver()` 随后释放 `rt_packets_lock`，才调用 handler。handler 返回后，dispatch 重新取得 `rt_packets_lock`，调用 `pt->unlock()`，即 `rtdm_fd_unlock()`。因此 barrier 入口所用的 `sock` 和 FD 被该次引用保护。

## barrier 所在锁区间

测试点位于 `rt_packet_rcv()` 入口 trace 之后、ifindex 检查和 `rtskb_acquire()` / `rtskb_clone()` / `sock->param_lock` 之前。此处 dispatch 已释放 `rt_packets_lock`；`rtdm_fd_lock()` 已释放 `fdtree_lock`。RTloopback 的发送路径同步调用 `rt_stack_deliver()`，因此发送线程会停在 callback；close 和控制线程分配其他 vCPU。

`rtdm_fd_close()` 在 `fdtree_lock` 内移除索引，释放锁后调用 `close_notify`；`rt_packet_close_notify()` 获取 `param_lock`，再通过 `rtdev_remove_pack()` 短暂获取 `rt_packets_lock`。这些锁均未被 barrier 持有。callback 内已有 FD 引用使最终 `rt_packet_close()` 延后，直到 callback 返回且 dispatch 执行 `rt_packet_unlock()`。barrier 不等最终 close 完成；独立控制线程观察内核 `cobalt_fd_close` 后写 `e81_release`。

## 退出与安全边界

仅 `CONFIG_XENO_DRIVERS_NET_RTPACKET_E81_TEST=y` 编入测试代码，Kconfig 默认 `n`。`e81_enable`、只读 `e81_hits`、`e81_release` 是模块参数。启用时，每次 callback 记录 hit，然后在无睡眠的 `cpu_relax()` 循环中等待 release 序号变化。15 秒硬截止时间使异常不会无限等待。退出日志明确标记 `RELEASED`、`TIMEOUT` 或 `DISABLED`；后两者不能作为成功释放。模块卸载的异常处理应先写 release 或 disable，再清理测试线程。

测试点不接触 skb 队列或引用计数。此阶段只验证单 callback 与 close；其他所有权、flush、pool、MSG_PEEK 场景仍须独立验证。
