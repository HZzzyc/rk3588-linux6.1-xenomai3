# 纯 Xenomai / Cobalt 通用实时基准测试

本目录仅包含通用实时性能测试，不包含任何 EtherCAT 主站、伺服或工业协议测试。

```text
benchmarks/
├── latency/
│   ├── run_latency.sh       # 官方 latency 自动化脚本（空载 + 可选重负载）
│   ├── parse_latency.py     # .out/.hist 汇总为 CSV
│   └── load_gen.c           # 通用后台负载生成器（CPU/内存/磁盘/回环 UDP）
├── cobalt_rt/
│   ├── cobalt_rt_bench.c    # Cobalt 周期定时 + 多轴 S 曲线实时计算基准
│   └── Makefile
├── governor/
│   └── run_governor_ab.sh   # schedutil vs performance 定频 A/B 脚本
└── results/
    ├── rk3588-latency-reference.md/.csv
    └── rk3588-cobalt-rt-reference.csv
```

## 1. 官方 latency（实验 1 等价）

在目标板上运行（需要 root 或具备实时权限）：

```bash
OUT_DIR=/tmp/xenomai-latency-results \
DURATION=30 \
CASES=all \
./benchmarks/latency/run_latency.sh
```

- 默认 `CASES=all` 运行 4 项空载与 2 项重负载：`t0/p1000`、`t0/p250`、`t1/p1000`、`t2/p1000`、`loaded_t0_p1000`、`loaded_t0_p250`，每项 `DURATION` 秒。
- 重负载默认自动编译并使用 `load_gen.c`（CPU 全核忙等 + 128 MiB 内存拷贝 + 16 MiB 限速磁盘读写 + 回环 UDP）；如需管理口 UDP 流，可设置 `LOAD_ETH_IP`（脚本不内置任何 IP）。也可用 `LOAD_CMD` 替换为自有负载命令。
- 唯一使用的官方参数与参考测量一致：`-t <mode> -p <period> -T <DURATION> -q -B 100 -H 100000 -g <hist>`。
- min/avg/max/overrun/msw 取自官方 `RTS` 行，P99/P99.9 由 `-g` 直方图统计；`parse_latency.py` 会生成 `latency_summary.csv`，并记录测前/测后 governor、频率与温度。
- 在 `performance` 全核定频下可能出现轻微提前唤醒，`RTS` 中 min/avg/max 为有符号值（可为负），这是官方工具的报告方式；P99/P99.9 使用直方图绝对延迟分布。

## 2. Cobalt 周期 + 多轴 S 曲线（实验 2 等价）

`cobalt_rt_bench.c` 使用 `clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME)` 与 `pthread_setschedparam(SCHED_FIFO, 99)`，周期执行多轴五次多项式 S 曲线（含速度/加速度/加加速度与轻量三角运算）计算：

```bash
cd benchmarks/cobalt_rt
make XENO_CONFIG=/usr/xenomai/bin/xeno-config
sudo ./cobalt_rt_bench 250 8 30 out.csv
# 参数：PERIOD_US AXES DURATION_S [CSV_PATH]
```

- `comp_wcet_us` 为单拍计算耗时最大值（可视为计算 WCET），`jit_*` 为有符号唤醒抖动，`overruns` 为本拍结束超过下一周期边界的次数。
- 每拍 CSV 列为 `tick,expected_rel_ns,wake_jitter_ns,compute_ns,missed`。
- 参考矩阵：周期 `1000/500/250 µs` × 轴数 `8/16/32` × 空载/重负载，每组 30 s。

## 3. schedutil vs performance 定频 A/B（实验 5 等价）

仅在支持 cpufreq 的平台（RK3588 等）使用，要求 root：

```bash
OUT_DIR=/tmp/xenomai-governor-ab \
DURATION=30 \
PERIODS="1000 250" \
./benchmarks/governor/run_governor_ab.sh
```

- 脚本先记录所有 `/sys/devices/system/cpu/cpufreq/policy*` 原始 governor，依次切换 `schedutil` 与 `performance`（`performance` 时核验 `scaling_cur_freq == scaling_max_freq`），运行官方 latency 并保存测前/测后频率与温度，退出时自动恢复原始 governor。
- 固定频率平台（无 cpufreq sysfs）不支持该实验，脚本会明确报错退出，不会修改任何状态。

## 4. RK3588 参考结果

`results/` 中保存了 LubanCat-5 V2（RK3588、Linux `6.1.99-lbc5-xeno`、Xenomai 3.2.9、`performance` 全核定频）的参考延迟摘要：

- 重点参考：`250 µs` 重负载用户态任务最大延迟 **5.174 µs**（0 overrun，30 s/120,000 拍）；
- 详细数据见 `results/rk3588-latency-reference.md`、`rk3588-latency-reference.csv` 与 `rk3588-cobalt-rt-reference.csv`。
