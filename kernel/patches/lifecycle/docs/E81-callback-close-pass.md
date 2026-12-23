# E8.1 单 callback-close 受控交错：PASS（限定范围）

完整串口日志：`logs/e81-blacklist-qemu.log`。启动命令与相关环境：`logs/e81-success-run-command.txt`。未覆盖此前 `logs/e81-minimal-qemu.log` 的 panic 证据。

启动使用 E8.1 staging Image 与 `e81-initramfs.cpio.gz`，追加 `initcall_blacklist=rockchip_drm_init`。日志记录 Cobalt 3.2.9 的 RTnet、RTpacket、RTloopback 加载成功。RTpacket 模块的 `e81_source=stage18-e8.1`、vermagic 和构建来源见 `audit/e81-build-proof.md`。Image SHA256 为 `b22327a768097935ed67b68f8010975daea8c5845b8d31eb55fd592a0a1a9f83`，initramfs 为 `581477f7e7e0e603ff0fd1d91196b22ba830a4ca4fc3bb2d6934fad6fe38ca89`，其中 RTpacket 模块为 `c83a8b6094e2e341a973f72799e08d4f2c9767b3c8422a5835e17b07dbbfea80`。

## 实际交错

| 次序 | 证据 |
| --- | --- |
| FD 引用取得 | `cobalt_rtnet_socket action=6`，此前 `cobalt_fd_lifetime action=1 refs=3`，vCPU 1 |
| callback 进入 barrier | `action=7`，`E81 barrier_hit=1 fd=3 release=0`，vCPU 1 |
| close 真正进入内核 | `cobalt_fd_close`，vCPU 2；`close_notify` `action=5`；用户态记录 `observed_kernel_close_begin` |
| 独立控制释放 | `E81 barrier_exit=1 reason=RELEASED seq=1` |
| callback 退出并释放 dispatch 引用 | `E81 callback_exit fd=3`，`action=10`，随后 FD 引用 `refs=1`、`refs=0`，vCPU 1 |
| final close | `rtdm_fd` 清理线程 vCPU 3 记录 RTpacket `action=3` 和 `action=4`，各一次 |
| 程序结果 | `send=64 close=0`，`E81 test_exit status=0`，`E81 child_status=0x0` |

日志没有 `Kernel panic`、Oops、KASAN、lockdep 异常或 `barrier_timeout`。本次 PASS 只覆盖单个 callback 已持有 FD 引用、尚未入队时与 close 的交错，以及引用排空和 final close。此时 callback 走 closing drop，未证明其他 skb 交接、设备注销、多 callback 或真实硬件安全。

此前未带 blacklist 参数的 QEMU 启动 FAIL 是保留的历史失败，见 `logs/e81-minimal-qemu.log`；本次启动参数解决了该启动阻断，不改变历史日志。
