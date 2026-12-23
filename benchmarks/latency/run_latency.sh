#!/usr/bin/env bash
# Automated official Xenomai latency suite:
#   idle:   t0/p1000, t0/p250, t1/p1000, t2/p1000
#   loaded: t0/p1000, t0/p250 (run with built-in load_gen or LOAD_CMD)
#
# Environment:
#   LATENCY_BIN  path to official latency tool (auto-detect /usr/xenomai/bin or /usr/bin)
#   OUT_DIR      output directory (default: ./latency-results)
#   DURATION     seconds per test (default: 30)
#   CASES        "idle", "loaded" or "all" (default: all)
#   LOAD_CMD     optional custom load command (runs until killed); otherwise
#                load_gen.c is compiled and used with LOAD_CPU/LOAD_MEM_MB/LOAD_DISK_MB
#   LOAD_ETH_IP  optional management IP for the load_gen UDP stream (no default)
#   LOAD_CPU     load_gen CPU workers (default: nproc)
#   LOAD_MEM_MB  load_gen memory copy size in MiB (default: 128)
#   LOAD_DISK_MB load_gen paced disk size in MiB (default: 16)
#   LOAD_SETTLE  seconds to wait after starting load (default: 2)
set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
OUT_DIR=${OUT_DIR:-$PWD/latency-results}
DURATION=${DURATION:-30}
CASES=${CASES:-all}
LOAD_CMD=${LOAD_CMD:-}
LOAD_CPU=${LOAD_CPU:-$(nproc 2>/dev/null || echo 4)}
LOAD_MEM_MB=${LOAD_MEM_MB:-128}
LOAD_DISK_MB=${LOAD_DISK_MB:-16}
LOAD_SETTLE=${LOAD_SETTLE:-2}

if [ -z "${LATENCY_BIN:-}" ]; then
    for c in /usr/xenomai/bin/latency /usr/bin/latency "$(command -v latency 2>/dev/null || true)"; do
        [ -n "$c" ] && [ -x "$c" ] && { LATENCY_BIN=$c; break; }
    done
fi
[ -n "${LATENCY_BIN:-}" ] && [ -x "$LATENCY_BIN" ] || {
    echo "official latency tool not found; set LATENCY_BIN" >&2
    exit 1
}
mkdir -p "$OUT_DIR"

capture_state() {
    local out=$1
    {
        echo "ts=$(date -Iseconds)"
        local pol="" p g cur max
        for p in /sys/devices/system/cpu/cpufreq/policy*; do
            [ -d "$p" ] || continue
            g=$(cat "$p/scaling_governor" 2>/dev/null || echo na)
            cur=$(cat "$p/scaling_cur_freq" 2>/dev/null || echo na)
            max=$(cat "$p/scaling_max_freq" 2>/dev/null || echo na)
            pol="${pol}${pol:+,}$(basename "$p"):$g:$cur:$max"
        done
        [ -n "$pol" ] || pol="fixed:no_cpufreq:na:na"
        local tmax=""
        for t in /sys/class/thermal/thermal_zone*/temp; do
            [ -r "$t" ] || continue
            local v
            v=$(cat "$t" 2>/dev/null || true)
            case "$v" in ''|*[!0-9-]*) continue ;; esac
            if [ -z "$tmax" ] || [ "$v" -gt "$tmax" ]; then tmax=$v; fi
        done
        echo "policies=$pol temp_max_mC=${tmax:-na} loadavg=$(cat /proc/loadavg)"
    } > "$out"
}

LOAD_PID=""
stop_load() {
    if [ -n "$LOAD_PID" ] && kill -0 "$LOAD_PID" 2>/dev/null; then
        kill -TERM "$LOAD_PID" 2>/dev/null || true
        for _ in $(seq 1 30); do kill -0 "$LOAD_PID" 2>/dev/null || break; sleep 0.5; done
        kill -KILL "$LOAD_PID" 2>/dev/null || true
        wait "$LOAD_PID" 2>/dev/null || true
    fi
    LOAD_PID=""
}
trap stop_load EXIT INT TERM

run_case() {
    local name=$1 tmode=$2 period=$3
    capture_state "$OUT_DIR/$name.pre"
    "$LATENCY_BIN" -t "$tmode" -p "$period" -T "$DURATION" -q -B 100 -H 100000 \
        -g "$OUT_DIR/$name.hist" > "$OUT_DIR/$name.out" 2>&1
    echo $? > "$OUT_DIR/$name.rc"
    capture_state "$OUT_DIR/$name.post"
    echo "latency $name done"
}

if [ "$CASES" = idle ] || [ "$CASES" = all ]; then
    run_case idle_t0_p1000 0 1000
    run_case idle_t0_p250 0 250
    run_case idle_t1_p1000 1 1000
    run_case idle_t2_p1000 2 1000
fi

if [ "$CASES" = loaded ] || [ "$CASES" = all ]; then
    if [ -z "$LOAD_CMD" ]; then
        LOAD_BIN="$OUT_DIR/load_gen"
        if [ ! -x "$LOAD_BIN" ] || [ "$SCRIPT_DIR/load_gen.c" -nt "$LOAD_BIN" ]; then
            gcc -O2 -Wall -Wextra "$SCRIPT_DIR/load_gen.c" -o "$LOAD_BIN" -lm
        fi
        load_args=(0 "$LOAD_CPU" "$LOAD_MEM_MB" "$LOAD_DISK_MB" 19002)
        if [ -n "${LOAD_ETH_IP:-}" ]; then
            load_args+=("$LOAD_ETH_IP" "${LOAD_ETH_PORT:-19001}")
        fi
        "$LOAD_BIN" "${load_args[@]}" > "$OUT_DIR/load.log" 2>&1 &
    else
        bash -c "exec $LOAD_CMD" > "$OUT_DIR/load.log" 2>&1 &
    fi
    LOAD_PID=$!
    echo "$LOAD_PID" > "$OUT_DIR/load.pid"
    sleep "$LOAD_SETTLE"
    run_case loaded_t0_p1000 0 1000
    run_case loaded_t0_p250 0 250
    stop_load
fi

if command -v python3 >/dev/null 2>&1; then
    python3 "$SCRIPT_DIR/parse_latency.py" "$OUT_DIR"
fi
echo "LATENCY-SUITE-OK output=$OUT_DIR"
