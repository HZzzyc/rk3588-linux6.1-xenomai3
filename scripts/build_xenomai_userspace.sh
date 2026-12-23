#!/usr/bin/env bash
# Cross-build Xenomai 3.2.9 userspace (Cobalt / SMP / AArch64) from upstream source.
#
# Environment:
#   XENOMAI_SRC      Xenomai 3.2.9 source tree (default: $PWD/xenomai-3.2.9)
#   XENOMAI_BUILD    build directory (default: $PWD/build/xenomai/build)
#   XENOMAI_STAGE    DESTDIR staging directory (default: $PWD/build/xenomai/dest)
#   CROSS_COMPILE    cross compiler prefix (default: aarch64-linux-gnu-)
#   TARGET_HOST      configure --host triplet (default: aarch64-linux-gnu)
#   BUILD_HOST       configure --build triplet (default: `gcc -dumpmachine`)
#   XENOMAI_PREFIX   install prefix (default: /usr/xenomai)
#   JOBS             parallel jobs (default: nproc)
#   CLEAN=1          remove an existing build/stage directory first
#   XENO_CONFIG_NATIVE_CC  native compiler recorded in target xeno-config (default: gcc)
#
# Usage:
#   build_xenomai_userspace.sh [--fetch]
# --fetch clones the upstream v3.2.9 tag if XENOMAI_SRC is absent (requires network).
set -euo pipefail

FETCH=0
while [ $# -gt 0 ]; do
    case "$1" in
        --fetch) FETCH=1 ;;
        -h|--help) sed -n '2,20p' "$0"; exit 0 ;;
        *) echo "unknown option: $1" >&2; exit 2 ;;
    esac
    shift
done

XENOMAI_SRC=${XENOMAI_SRC:-$PWD/xenomai-3.2.9}
XENOMAI_WORK=${XENOMAI_WORK:-$PWD/build/xenomai}
XENOMAI_BUILD=${XENOMAI_BUILD:-$XENOMAI_WORK/build}
XENOMAI_STAGE=${XENOMAI_STAGE:-$XENOMAI_WORK/dest}
CROSS_COMPILE=${CROSS_COMPILE:-aarch64-linux-gnu-}
TARGET_HOST=${TARGET_HOST:-aarch64-linux-gnu}
BUILD_HOST=${BUILD_HOST:-$(gcc -dumpmachine 2>/dev/null || echo x86_64-pc-linux-gnu)}
XENOMAI_PREFIX=${XENOMAI_PREFIX:-/usr/xenomai}
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 4)}
XENO_CONFIG_NATIVE_CC=${XENO_CONFIG_NATIVE_CC:-gcc}

if [ ! -f "$XENOMAI_SRC/configure.ac" ]; then
    if [ "$FETCH" -eq 1 ]; then
        command -v git >/dev/null 2>&1 || { echo "git is required for --fetch" >&2; exit 1; }
        mkdir -p "$(dirname "$XENOMAI_SRC")"
        git clone --depth 1 --branch v3.2.9 \
            https://gitlab.com/Xenomai/xenomai3/xenomai.git "$XENOMAI_SRC"
    else
        echo "Xenomai source not found: $XENOMAI_SRC" >&2
        echo "set XENOMAI_SRC or rerun with --fetch (requires network)." >&2
        exit 1
    fi
fi

ver=$(cat "$XENOMAI_SRC/config/version-label" 2>/dev/null || true)
if [ "$ver" != "3.2.9" ]; then
    echo "warning: expected Xenomai 3.2.9 source, found version '${ver:-unknown}'" >&2
fi
if command -v "${CROSS_COMPILE}gcc" >/dev/null 2>&1; then
    echo "cross compiler: $("${CROSS_COMPILE}gcc" --version | head -1)"
else
    echo "warning: ${CROSS_COMPILE}gcc not found in PATH; configure/make may fail" >&2
fi

if [ "${CLEAN:-0}" = 1 ]; then
    rm -rf "$XENOMAI_BUILD" "$XENOMAI_STAGE"
fi
mkdir -p "$XENOMAI_BUILD" "$XENOMAI_STAGE"

if [ ! -x "$XENOMAI_SRC/configure" ]; then
    (cd "$XENOMAI_SRC" && ./scripts/bootstrap)
fi

if [ ! -f "$XENOMAI_BUILD/Makefile" ]; then
    (cd "$XENOMAI_BUILD" && "$XENOMAI_SRC/configure" \
        --build="$BUILD_HOST" --host="$TARGET_HOST" \
        --with-core=cobalt --enable-smp --prefix="$XENOMAI_PREFIX")
fi

make -C "$XENOMAI_BUILD" -j"$JOBS"
make -C "$XENOMAI_BUILD" DESTDIR="$XENOMAI_STAGE" install

xeno_config="$XENOMAI_STAGE${XENOMAI_PREFIX}/bin/xeno-config"
if [ -f "$xeno_config" ]; then
    # xeno-config is a target-side helper; its --cc output should point to a
    # compiler that exists on the target board (normally native gcc).
    sed -i "s|^XENO_CC=\".*\"$|XENO_CC=\"${XENO_CONFIG_NATIVE_CC}\"|" "$xeno_config" || true
    grep -q '^XENO_CC="' "$xeno_config" || true
    # The staged helper is a shell script and can be sanity-checked on the host.
    "$xeno_config" --prefix >/dev/null
    "$xeno_config" --core >/dev/null
    "$xeno_config" --version >/dev/null
fi

echo "XENOMAI-USERSPACE-BUILD-OK"
echo "source : $XENOMAI_SRC"
echo "build  : $XENOMAI_BUILD"
echo "stage  : $XENOMAI_STAGE$XENOMAI_PREFIX"
if [ -x "$xeno_config" ]; then
    echo "xeno-config: prefix=$("$xeno_config" --prefix) core=$("$xeno_config" --core) version=$("$xeno_config" --version)"
fi
