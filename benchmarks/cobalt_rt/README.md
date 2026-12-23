# Cobalt periodic task + multi-axis S-curve benchmark

`cobalt_rt_bench.c` creates a `SCHED_FIFO` priority-99 task that wakes with
`clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME)` and evaluates a quintic
minimum-jerk S-curve for 8/16/32 axes on every tick.

```bash
# On the target board (Xenomai userspace installed under /usr/xenomai)
make XENO_CONFIG=/usr/xenomai/bin/xeno-config
sudo ./cobalt_rt_bench 250 8 30 idle_p250_a8.csv
# Usage: cobalt_rt_bench PERIOD_US AXES DURATION_S [CSV_PATH]
```

The result line starts with `COBALT-RT-RESULT` and reports jitter percentiles,
compute-time percentiles/WCET, overruns, errors and `/proc/xenomai/sched/stat`
MSW/PF deltas. The per-tick CSV contains
`tick,expected_rel_ns,wake_jitter_ns,compute_ns,missed`.
