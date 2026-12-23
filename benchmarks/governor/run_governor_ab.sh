#!/usr/bin/env bash
# A/B compare cpufreq governor A (default schedutil) vs B (default performance)
# using the official Xenomai latency tool. Saves and restores all original
# governors even when interrupted.
#
# Environment:
#   LATENCY_BIN  official latency path (auto-detected under /usr/xenomai/bin or /usr/bin)
#   OUT_DIR      output directory (default: ./governor-ab-results)
#   DURATION     seconds per latency test (default: 30)
#   PERIODS      space-separated periods in us (default: "1000 250")
#   GOV_A        baseline governor (default: schedutil)
#   GOV_B        comparison governor (default: performance)
#   TEST_MODE    official latency -t mode (default: 0 = user task)
#   XENOMAI_RT_STATE_DIR optional persistent backup dir for original governors
set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
OUT_DIR=${OUT_DIR:-$PWD/governor-ab-results}
DURATION=${DURATION:-30}
PERIODS=${PERIODS:-"1000 250"}
GOV_A=${GOV_A:-schedutil}
GOV_B=${GOV_B:-performance}
TEST_MODE=${TEST_MODE:-0}
STATE_DIR=${XENOMAI_RT_STATE_DIR:-$OUT_DIR/original-governors}

if [ -z "${LATENCY_BIN:-}" ]; then
    for c in /usr/xenomai/bin/latency /usr/bin/latency "$(command -v latency 2>/dev/null || true)"; do
        [ -n "$c" ] && [ -x "$c" ] && { LATENCY_BIN=$c; break; }
    done
fi
[ -n "${LATENCY_BIN:-}" ] && [ -x "$LATENCY_BIN" ] || {
    echo "official latency tool not found; set LATENCY_BIN" >&2
    exit 1
}
mkdir -p "$OUT_DIR" "$STATE_DIR"

mapfile -t POLICIES < <(for p in /sys/devices/system/cpu/cpufreq/policy*; do [ -d "$p" ] && echo "$p"; done)
if [ "${#POLICIES[@]}" -eq 0 ]; then
    echo "no cpufreq policy under /sys/devices/system/cpu; this platform has fixed frequency" >&2
    exit 1
fi

capture_state() {
    local out=$1
    {
        echo "ts=$(date -Iseconds)"
        local pol="" g cur max
        for p in "${POLICIES[@]}"; do
            g=$(cat "$p/scaling_governor" 2>/dev/null || echo na)
            cur=$(cat "$p/scaling_cur_freq" 2>/dev/null || echo na)
            max=$(cat "$p/scaling_max_freq" 2>/dev/null || echo na)
            pol="${pol}${pol:+,}$(basename "$p"):$g:$cur:$max"
        done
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

restore_governors() {
    for p in "${POLICIES[@]}"; do
        local name backup orig
        name=$(basename "$p")
        backup="$STATE_DIR/$name.governor"
        [ -e "$backup" ] || continue
        orig=$(cat "$backup")
        echo "$orig" > "$p/scaling_governor" 2>/dev/null || true
    done
    echo "restore check:"
    for p in "${POLICIES[@]}"; do
        printf '  %s governor=%s cur=%s max=%s\n' "$(basename "$p")" \
            "$(cat "$p/scaling_governor" 2>/dev/null || echo na)" \
            "$(cat "$p/scaling_cur_freq" 2>/dev/null || echo na)" \
            "$(cat "$p/scaling_max_freq" 2>/dev/null || echo na)"
    done
}
trap restore_governors EXIT
trap 'restore_governors; exit 130' INT TERM

capture_state "$OUT_DIR/governor_pre.txt"
for p in "${POLICIES[@]}"; do
    name=$(basename "$p")
    cat "$p/scaling_governor" > "$STATE_DIR/$name.governor"
done

set_governor() {
    local gov=$1
    for p in "${POLICIES[@]}"; do
        echo "$gov" > "$p/scaling_governor"
        local i=0 cur max g
        while [ "$i" -lt 50 ]; do
            g=$(cat "$p/scaling_governor")
            cur=$(cat "$p/scaling_cur_freq")
            max=$(cat "$p/scaling_max_freq")
            if [ "$g" = "$gov" ]; then
                if [ "$gov" != performance ] || [ "$cur" = "$max" ]; then
                    break
                fi
            fi
            sleep 0.05
            i=$((i + 1))
        done
        printf 'set %s: %s governor=%s cur=%s max=%s\n' "$gov" "$(basename "$p")" \
            "$g" "$cur" "$max" | tee -a "$OUT_DIR/state_changes.log"
        if [ "$g" != "$gov" ] || { [ "$gov" = performance ] && [ "$cur" != "$max" ]; }; then
            echo "failed to switch $(basename "$p") to $gov" >&2
            exit 1
        fi
    done
}

run_group() {
    local label=$1 gov=$2
    set_governor "$gov"
    for period in $PERIODS; do
        local name="${label}_idle_t${TEST_MODE}_p${period}"
        capture_state "$OUT_DIR/$name.pre"
        "$LATENCY_BIN" -t "$TEST_MODE" -p "$period" -T "$DURATION" -q \
            -B 100 -H 100000 -g "$OUT_DIR/$name.hist" > "$OUT_DIR/$name.out" 2>&1
        echo $? > "$OUT_DIR/$name.rc"
        capture_state "$OUT_DIR/$name.post"
        echo "governor A/B $name done ($gov)"
    done
}

run_group A "$GOV_A"
run_group B "$GOV_B"
capture_state "$OUT_DIR/governor_post.txt"
restore_governors
trap - EXIT INT TERM

if command -v python3 >/dev/null 2>&1; then
    python3 "$SCRIPT_DIR/../latency/parse_latency.py" "$OUT_DIR"
fi
echo "GOVERNOR-AB-OK output=$OUT_DIR"
