#!/bin/bash
# Build U-Boot for the HTC Dream (T-Mobile G1 / trout, Qualcomm MSM7201A)
# from an upstream U-Boot tree and wrap u-boot.bin as an HBOOT Android v0
# boot image.
#
# usage: [CROSS_COMPILE=...] [JOBS=...] [UBOOT_BUILD=...] \
#        build-uboot.sh <upstream-u-boot-src> [outdir]
set -euo pipefail

R=$(cd "$(dirname "$0")" && pwd)
S=$(realpath "${1:?usage: build-uboot.sh <upstream-u-boot-src> [outdir]}")
O=$(realpath -m "${2:-$R/out}")
CROSS_COMPILE=${CROSS_COMPILE:-arm-linux-musleabi-}
B=${UBOOT_BUILD:-$O/.uboot-build}

command -v "${CROSS_COMPILE}gcc" >/dev/null || {
    echo "No ${CROSS_COMPILE}gcc in PATH; set CROSS_COMPILE to an ARM cross toolchain" >&2
    exit 1
}
[ -d "$S/arch/arm" ] || { echo "$S is not a U-Boot source tree" >&2; exit 1; }

if ! grep -q 'config TARGET_HTC_DREAM' "$S/arch/arm/Kconfig"; then
    git -C "$S" apply "$R/uboot-dream.patch"
fi

mkdir -p "$B" "$O"
make -C "$S" O="$B" CROSS_COMPILE="$CROSS_COMPILE" htc_dream_defconfig >/dev/null
make -C "$S" O="$B" CROSS_COMPILE="$CROSS_COMPILE" -j"${JOBS:-$(nproc)}"
[ -f "$B/u-boot.bin" ] || { echo "U-Boot build produced no u-boot.bin" >&2; exit 1; }

cp "$B/u-boot.bin" "$O/u-boot.bin"
python3 "$R/tools/mkbootimg-uboot.py" "$B/u-boot.bin" "$O/uboot-dream-boot.img"
echo "U-Boot binary: $O/u-boot.bin"
echo "HBOOT boot image: $O/uboot-dream-boot.img"
sha256sum "$O/u-boot.bin" "$O/uboot-dream-boot.img"
