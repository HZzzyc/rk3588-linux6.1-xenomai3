#!/usr/bin/env bash
# Cross-build Linux 6.1.99 + Dovetail + Xenomai 3.2.9 kernel Image and modules.
#
# Environment:
#   SDK_ROOT        SDK root (default: current directory)
#   KERNEL_SRC      patched kernel source (default: $SDK_ROOT/kernel-6.1)
#   ARCH            target architecture (default: arm64)
#   CROSS_COMPILE   cross compiler prefix (default: aarch64-linux-gnu-)
#   OUT_DIR         out-of-tree build directory (default: $PWD/build/kernel)
#   DEFCONFIG       defconfig/full .config path
#   JOBS            parallel build jobs (default: nproc)
#   MODULE_INSTALL_DIR install root for modules (default: $OUT_DIR/modules)
set -euo pipefail

SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
REPO_ROOT=$(cd -- "$SCRIPT_DIR/.." && pwd)
SDK_ROOT=${SDK_ROOT:-$PWD}
KERNEL_SRC=${KERNEL_SRC:-$SDK_ROOT/kernel-6.1}
ARCH=${ARCH:-arm64}
CROSS_COMPILE=${CROSS_COMPILE:-aarch64-linux-gnu-}
OUT_DIR=${OUT_DIR:-$PWD/build/kernel}
JOBS=${JOBS:-$(nproc 2>/dev/null || echo 4)}
DEFCONFIG=${DEFCONFIG:-$REPO_ROOT/kernel/configs/rk3588_lubancat5_v2_xenomai_defconfig}
MODULE_INSTALL_DIR=${MODULE_INSTALL_DIR:-$OUT_DIR/modules}

[ -d "$KERNEL_SRC" ] || { echo "kernel source not found: $KERNEL_SRC" >&2; exit 1; }
[ -f "$KERNEL_SRC/Makefile" ] || { echo "not a kernel tree: $KERNEL_SRC" >&2; exit 1; }
[ -f "$DEFCONFIG" ] || { echo "config not found: $DEFCONFIG" >&2; exit 1; }
if [ -n "$CROSS_COMPILE" ] && ! command -v "${CROSS_COMPILE}gcc" >/dev/null 2>&1; then
    echo "cross compiler not found: ${CROSS_COMPILE}gcc" >&2
    echo "set CROSS_COMPILE or install the ARM64 toolchain." >&2
    exit 1
fi

if ! grep -q 'Kconfig.dovetail' "$KERNEL_SRC/kernel/Kconfig" 2>/dev/null; then
    echo "warning: kernel tree does not look Dovetail-patched; run scripts/apply_patches.sh first" >&2
fi

mkdir -p "$OUT_DIR"
cp -f "$DEFCONFIG" "$OUT_DIR/.config"

MAKE=(make -C "$KERNEL_SRC" O="$OUT_DIR" ARCH="$ARCH" CROSS_COMPILE="$CROSS_COMPILE")
"${MAKE[@]}" olddefconfig

require_cfg() {
    grep -q "^$1$" "$OUT_DIR/.config" || { echo "missing required config: $1" >&2; exit 1; }
}
for cfg in CONFIG_DOVETAIL=y CONFIG_IRQ_PIPELINE=y CONFIG_XENOMAI=y \
           CONFIG_SMP=y CONFIG_DEBUG_FS=y; do
    require_cfg "$cfg"
done
if grep -q '^CONFIG_PREEMPT_RT=y$' "$OUT_DIR/.config"; then
    echo "CONFIG_PREEMPT_RT must not be enabled with Dovetail/IRQ_PIPELINE" >&2
    exit 1
fi

echo "building kernel version: $(make -s -C "$KERNEL_SRC" O="$OUT_DIR" ARCH="$ARCH" kernelrelease 2>/dev/null || echo unknown)"
"${MAKE[@]}" -j"$JOBS" Image modules
"${MAKE[@]}" INSTALL_MOD_PATH="$MODULE_INSTALL_DIR" modules_install

echo "KERNEL-BUILD-OK"
echo "image:  $OUT_DIR/arch/$ARCH/boot/Image"
echo "config: $OUT_DIR/.config"
echo "modules: $MODULE_INSTALL_DIR"
