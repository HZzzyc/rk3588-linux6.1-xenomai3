# E8.1 设备 flush / unregister 与 callback 审计

## 两条不同路径

RTDM packet 设备注销在 `rtdm_dev_unregister()` 中先将 `dev->magic` 改为无效，调用 `rtdm_device_flush_fds()`，再等 `dev->refcount == 0`。flush 在 `fdtree_lock` 下从 `openfd_list` 移出 FD、标记 `stale`，临时持有引用，然后释放该锁调用 `close_notify`。`rt_packet_close_notify()` 在 `param_lock` 下设置 `RT_SOCKET_CLOSING`，用 `rtdev_remove_pack()` 从全局 packet handler 表移除绑定，最后唤醒 recv waiters。已有 callback 在 dispatch 阶段持有独立 FD 引用，且 barrier 处没有 `fdtree_lock`、`param_lock` 或 `rt_packets_lock`；flush 可前进，已有 callback 释放后才会进入 final close。flush 本身不等待 callback 排空；注销在后续 `dev->refcount` 等待。控制线程不得等待注销完成才释放 barrier。

RTloopback 网络设备注销走 `loopback_cleanup()` → `rt_unregister_rtnetdev()` → `rtdev_free()`。`rt_unregister_rtnetdev()` 从设备索引移除 rtdev，触发 event hook、unmap，并检查引用；它不调用 `rtdev_remove_pack()`，因此并不直接解绑 protocol handler。RTpacket 发送在 `rt_packet_sendmsg()` 中通过 `rtdev_get_by_index()` 持有 rtdev 引用，直到同步 `rtdev_xmit()` 返回后才 `rtdev_dereference()`。RTloopback 同步调用 `rt_stack_deliver()`，所以 barrier 内的发送线程还持有设备引用。`rt_alloc_etherdev()` 将 `THIS_MODULE` 设为 `rt_owner`，设备引用阻止正常 module unload；不能通过 `delete_module(rt_loopback)` 在 barrier 未释放时真正进入注销。强制卸载或绕过引用会破坏测试前提，禁止使用。

## skb 和队列

正常接收时 `rt_packet_rcv()` 对非 ETH_P_ALL skb 执行 `rtskb_acquire()`，把池记账从发送池转至 socket 池，然后在 `param_lock` 下 enqueue。close_notify 只标记 closing、解绑、唤醒，不 purge；final `rt_packet_close()` 从 incoming 队列逐个 dequeue 并 `kfree_rtskb()`。若 callback 在 close_notify 后恢复，它走 closing drop，直接 `kfree_rtskb()`。`kfree_rtskb()` 在本配置中把 skb 归还 pool，底层内存由池释放阶段处理。`MSG_PEEK` 从队列取出 skb 后，要么在非 closing 情况下重新入队，要么 closing 时归还 pool；没有单独的 skb 引用副本。

网络设备注销与 socket 队列是另一个风险：socket 中的 skb 保存 `skb->rtdev` 裸指针；`rt_packet_recvmsg()` 会访问该指针，而 enqueue 未见额外 rtdev 引用。若设备注销与已排队 skb 并行，现有代码无法仅凭 FD 引用证明设备指针安全。该路径标记 **UNKNOWN**，不能用 barrier 强制触发卸载来宣称安全。网络设备 unregister 测试暂为 **NOT-RUN**；可安全测试的候选是 RTDM packet 设备的独立 flush 钩子，需与 module unload 区分。
