# Official latency automation

- `run_latency.sh`: runs `t0/p1000`, `t0/p250`, `t1/p1000`, `t2/p1000` idle and
  `t0/p1000`, `t0/p250` under a built-in `load_gen` workload (or custom `LOAD_CMD`).
- `load_gen.c`: portable CPU/memory/disk/UDP load generator; disk file is placed in
  `$TMPDIR` (or `/tmp`) and removed on exit. No network destination is hard-coded;
  set `LOAD_ETH_IP` only if you want management-interface UDP traffic.
- `parse_latency.py`: converts `.out` + `.hist` + `.pre/.post` state files into
  `latency_summary.csv`.

Run as root or with appropriate RT/memlock permissions:

```bash
OUT_DIR=/tmp/latency-results CASES=all DURATION=30 ./run_latency.sh
```
