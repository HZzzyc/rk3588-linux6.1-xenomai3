#!/bin/sh
# Switch all available cpufreq policies to the "performance" governor and
# record original values so they can be restored after benchmarking.
set -eu

ACTION="${1:-status}"
STATE_DIR="${XENOMAI_RT_STATE_DIR:-/run/xenomai-rt-performance}"
SYS_CPU="${SYS_CPU_PATH:-/sys/devices/system/cpu}"

policies() {
    for p in "$SYS_CPU"/cpufreq/policy*; do
        [ -d "$p" ] && printf '%s\n' "$p"
    done
}

if ! policies | grep -q .; then
    echo "xenomai-rt-performance: no cpufreq policy under $SYS_CPU (fixed frequency or cpufreq disabled)" >&2
    [ "$ACTION" = status ] && exit 0
    exit 1
fi

case "$ACTION" in
apply)
    mkdir -p "$STATE_DIR"
    for p in $(policies); do
        name=$(basename "$p")
        backup="$STATE_DIR/$name.governor"
        if [ ! -e "$backup" ]; then
            cat "$p/scaling_governor" > "$backup"
        fi
        orig=$(cat "$backup")
        echo performance > "$p/scaling_governor"
        i=0
        while [ "$i" -lt 50 ]; do
            cur=$(cat "$p/scaling_cur_freq")
            max=$(cat "$p/scaling_max_freq")
            gov=$(cat "$p/scaling_governor")
            [ "$gov" = performance ] && [ "$cur" = "$max" ] && break
            sleep 0.05
            i=$((i + 1))
        done
        printf 'policy=%s original=%s governor=%s cur_khz=%s max_khz=%s\n' \
            "$name" "$orig" "$gov" "$cur" "$max"
        [ "$gov" = performance ] && [ "$cur" = "$max" ] || {
            echo "xenomai-rt-performance: failed to verify $name" >&2
            exit 1
        }
    done
    ;;
restore)
    [ -d "$STATE_DIR" ] || { echo "xenomai-rt-performance: no saved state in $STATE_DIR" >&2; exit 0; }
    for p in $(policies); do
        name=$(basename "$p")
        backup="$STATE_DIR/$name.governor"
        [ -e "$backup" ] || continue
        orig=$(cat "$backup")
        echo "$orig" > "$p/scaling_governor"
        sleep 0.1
        printf 'policy=%s restored=%s cur_khz=%s\n' "$name" \
            "$(cat "$p/scaling_governor")" "$(cat "$p/scaling_cur_freq")"
    done
    ;;
status)
    for p in $(policies); do
        printf 'policy=%s governor=%s cur_khz=%s max_khz=%s temp=%s\n' \
            "$(basename "$p")" "$(cat "$p/scaling_governor")" \
            "$(cat "$p/scaling_cur_freq")" "$(cat "$p/scaling_max_freq")" \
            "$(for t in /sys/class/thermal/thermal_zone*/temp; do [ -r "$t" ] && cat "$t"; done | sort -n | tail -1)"
    done
    ;;
*)
    echo "usage: $0 {apply|restore|status}" >&2
    exit 2
    ;;
esac
