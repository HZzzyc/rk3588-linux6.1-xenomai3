#!/usr/bin/env python3
"""Parse official Xenomai latency .out/.hist files into a summary CSV.

Usage: parse_latency.py [RESULT_DIR]

Expected files in RESULT_DIR: NAME.out, NAME.hist, optional NAME.pre/NAME.post
produced by run_latency.sh or run_governor_ab.sh.
"""
import csv
import glob
import os
import re
import sys


def parse_out(path):
    rts = None
    for line in open(path, errors="replace"):
        if line.startswith("RTS|"):
            rts = line
    if not rts:
        return None
    vals = [p.strip() for p in rts.split("|")[1:]]
    return {
        "min": float(vals[0]),
        "avg": float(vals[1]),
        "max": float(vals[2]),
        "overrun": int(vals[3]),
        "msw": int(vals[4]),
        "elapsed": vals[5],
    }


def parse_hist(path):
    buckets = []
    for line in open(path, errors="replace"):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        m = re.match(r"^([0-9.+\-eE]+)\s+(\d+)$", line)
        if not m:
            continue
        buckets.append((float(m.group(1)), max(0, int(m.group(2)) - 1)))
    actual = [(x, c) for x, c in buckets if c > 0]
    total = sum(c for _, c in actual)
    if not total:
        return {"total": 0}
    cum = 0
    p99 = p999 = None
    for x, c in actual:
        cum += c
        if p99 is None and cum >= total * 0.99:
            p99 = x
        if p999 is None and cum >= total * 0.999:
            p999 = x
    return {"total": total, "p99": p99, "p999": p999}


def parse_state(path):
    out = {}
    if not os.path.exists(path):
        return out
    txt = open(path, errors="replace").read().strip()
    for tok in txt.split():
        if "=" in tok:
            k, v = tok.split("=", 1)
            out[k] = v
    freqs, govs = [], []
    for item in out.get("policies", "").split(","):
        parts = item.split(":")
        if len(parts) == 4:
            name, gov, cur, _max = parts
            govs.append(gov)
            freqs.append(f"{name}={(float(cur) / 1000):.0f}" if cur.isdigit() else f"{name}=na")
    res = {
        "governor": ",".join(sorted(set(govs))) if govs else "fixed_no_cpufreq",
        "freq_mhz": ",".join(freqs) if freqs else "fixed_no_cpufreq",
    }
    tm = out.get("temp_max_mC", "")
    if tm and tm.lstrip("-").isdigit():
        res["temp_c"] = f"{int(tm) / 1000:.3f}"
    else:
        res["temp_c"] = ""
    return res


def main():
    out_dir = sys.argv[1] if len(sys.argv) > 1 else "latency-results"
    rows = []
    for path in sorted(glob.glob(os.path.join(out_dir, "*.out"))):
        name = os.path.basename(path)[:-4]
        parsed = parse_out(path)
        if not parsed:
            continue
        hist = parse_hist(path[:-4] + ".hist") if os.path.exists(path[:-4] + ".hist") else {}
        pre = parse_state(path[:-4] + ".pre")
        post = parse_state(path[:-4] + ".post")
        m = re.search(r"_p(\d+)$", name)
        rows.append({
            "test": name,
            "period_us": m.group(1) if m else "",
            "min_us": f"{parsed['min']:.3f}",
            "avg_us": f"{parsed['avg']:.3f}",
            "p99_us": f"{hist['p99']:.3f}" if hist.get("p99") is not None else "",
            "p999_us": f"{hist['p999']:.3f}" if hist.get("p999") is not None else "",
            "max_us": f"{parsed['max']:.3f}",
            "overrun": parsed["overrun"],
            "msw": parsed["msw"],
            "hist_samples": hist.get("total", 0),
            "elapsed": parsed["elapsed"],
            "governor_pre": pre.get("governor", ""),
            "freq_pre_mhz": pre.get("freq_mhz", ""),
            "temp_pre_c": pre.get("temp_c", ""),
            "temp_post_c": post.get("temp_c", ""),
            "temp_delta_c": (f"{float(post.get('temp_c')) - float(pre.get('temp_c')):.3f}"
                             if pre.get("temp_c") and post.get("temp_c") else ""),
        })
    cols = ["test", "period_us", "min_us", "avg_us", "p99_us", "p999_us", "max_us",
            "overrun", "msw", "hist_samples", "elapsed", "governor_pre",
            "freq_pre_mhz", "temp_pre_c", "temp_post_c", "temp_delta_c"]
    out_csv = os.path.join(out_dir, "latency_summary.csv")
    with open(out_csv, "w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=cols)
        w.writeheader()
        w.writerows(rows)
    print(f"wrote {out_csv} ({len(rows)} tests)")


if __name__ == "__main__":
    main()
