# Cpufreq governor A/B benchmark

`run_governor_ab.sh` saves original governors for every
`/sys/devices/system/cpu/cpufreq/policy*`, runs the official Xenomai `latency`
tool under governor A (`schedutil` by default) and governor B (`performance` by
default) at 1000/250 us periods, records frequencies and thermal-zone
temperatures before/after every run, and restores the original governors in an
EXIT/INT/TERM trap.

```bash
sudo OUT_DIR=/tmp/governor-ab DURATION=30 PERIODS="1000 250" ./run_governor_ab.sh
```

Platforms without cpufreq sysfs (fixed-frequency SoCs) are rejected explicitly
because there is no governor to switch.
