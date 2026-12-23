# 通用实时运行环境配置（rootfs-configs）

这些文件均为通用 `xenomai-rt` 配置示例，可按目标 rootfs 结构调整后安装：

```bash
ROOTFS=/path/to/rootfs
cp -a rootfs-configs/etc/. "$ROOTFS/etc/"
install -D -m 0755 rootfs-configs/usr/local/sbin/xenomai-rt-performance.sh \
    "$ROOTFS/usr/local/sbin/xenomai-rt-performance.sh"

# 目标系统启用 debugfs 挂载（示例单元）
systemctl enable sys-kernel-debug.mount
ldconfig
```

- `xenomai-rt-performance.sh apply`：记录各 cpufreq policy 原始 governor 到
  `/run/xenomai-rt-performance`，再切换为 `performance`，并验证
  `scaling_cur_freq == scaling_max_freq`。
- `xenomai-rt-performance.sh restore`：恢复记录下的原始 governor。
- `xenomai-rt-performance.sh status`：打印 governor、当前/最大频率与最高 SoC 温度。
- 若系统没有 `/sys/devices/system/cpu/cpufreq/policy*`（固定频率平台），脚本会明确提示且不修改任何状态。
