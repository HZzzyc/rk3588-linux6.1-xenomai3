#!/usr/bin/env bash
# Apply the Xenomai/Dovetail kernel patch series to a Linux 6.1.99 baseline.
#
# Environment:
#   SDK_ROOT        SDK root directory (default: current directory)
#   KERNEL_SRC      Linux kernel source tree (default: $SDK_ROOT/kernel-6.1)
#   BASELINE_COMMIT expected baseline commit (default: 1bc19c52...)
#   ALLOW_OTHER_BASELINE=1 allow applying to a different commit (unsafe)
#
# Usage:
#   apply_patches.sh [--check] [--with-optional-dts] [--reverse]
#
# The patch context was generated against Linux 6.1.99 (LubanCat SDK
# kernel-6.1 commit 1bc19c520831b6d0ca7d7afb4639189a2064e9bc).
set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd -- "$SCRIPT_DIR/.." && pwd)
SDK_ROOT=${SDK_ROOT:-$PWD}
KERNEL_SRC=${KERNEL_SRC:-$SDK_ROOT/kernel-6.1}
BASELINE_COMMIT=${BASELINE_COMMIT:-1bc19c520831b6d0ca7d7afb4639189a2064e9bc}
PATCH_DIR="$REPO_ROOT/kernel/patches"
MAIN_PATCH="$PATCH_DIR/0001-xenomai-3.2.9-dovetail-rk3588.patch"
OPTIONAL_DTS="$PATCH_DIR/optional/0001-rk3588-lubancat-5-v2-gmac0-rtnet-isolation.patch"

check_only=0
with_optional=0
reverse=0
while [ $# -gt 0 ]; do
    case "$1" in
        --check) check_only=1 ;;
        --with-optional-dts) with_optional=1 ;;
        --reverse) reverse=1 ;;
        -h|--help)
            sed -n '2,18p' "$0"; exit 0 ;;
        *) echo "unknown option: $1" >&2; exit 2 ;;
    esac
    shift
done

[ -d "$KERNEL_SRC" ] || { echo "kernel source not found: $KERNEL_SRC" >&2; exit 1; }
[ -f "$KERNEL_SRC/Makefile" ] || { echo "not a kernel tree: $KERNEL_SRC" >&2; exit 1; }
[ -f "$MAIN_PATCH" ] || { echo "main patch missing: $MAIN_PATCH" >&2; exit 1; }

if [ -d "$KERNEL_SRC/.git" ] && command -v git >/dev/null 2>&1; then
    head=$(GIT_OPTIONAL_LOCKS=0 git -C "$KERNEL_SRC" rev-parse HEAD 2>/dev/null || true)
    if [ -n "$head" ] && [ "$head" != "$BASELINE_COMMIT" ] &&
       [ "${ALLOW_OTHER_BASELINE:-0}" != 1 ]; then
        echo "baseline mismatch: HEAD=$head expected=$BASELINE_COMMIT" >&2
        echo "set ALLOW_OTHER_BASELINE=1 only if you know the tree is compatible." >&2
        exit 1
    fi
fi

apply_one() {
    local patch_file=$1
    local label=$2
    [ -f "$patch_file" ] || { echo "missing $label patch: $patch_file" >&2; exit 1; }
    echo "== $label: $(basename "$patch_file")"
    if command -v git >/dev/null 2>&1 && [ -d "$KERNEL_SRC/.git" ]; then
        local args=(apply)
        [ "$check_only" -eq 1 ] && args+=(--check)
        [ "$reverse" -eq 1 ] && args+=(--reverse)
        GIT_OPTIONAL_LOCKS=0 git -C "$KERNEL_SRC" "${args[@]}" "$patch_file"
    else
        local args=(-p1 --batch)
        [ "$check_only" -eq 1 ] && args+=(--dry-run)
        [ "$reverse" -eq 1 ] && args+=(-R)
        (cd "$KERNEL_SRC" && patch "${args[@]}" < "$patch_file")
    fi
}

echo "kernel source : $KERNEL_SRC"
echo "patches       : $PATCH_DIR"
apply_one "$MAIN_PATCH" "main Xenomai/Dovetail patch"
if [ "$with_optional" -eq 1 ]; then
    apply_one "$OPTIONAL_DTS" "optional GMAC0 isolation DTS patch"
fi
if [ "$check_only" -eq 1 ]; then
    echo "PATCH-CHECK-OK"
else
    echo "PATCH-APPLY-OK"
fi
