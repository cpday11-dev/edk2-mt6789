#!/usr/bin/env bash
# Build Coolpad CPDAY11 (MediaTek MT6789 / Helio G99) EDK2 / Project Mu UEFI
# firmware (RELEASE and/or DEBUG) and export ready-to-flash Android Boot Header
# v4 images (boot_edk2_*.img + vendor_boot_edk2.img). Does NOT flash any device.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
OUT_DIR="${OUT_DIR:-$SCRIPT_DIR/out}"
VENV_DIR="${VENV_DIR:-}"
PYTHON="${PYTHON:-}"
DTB_IMG="${DTB_IMG:-}"
KERNEL_DTB="${KERNEL_DTB:-}"
MKBOOTIMG="${MKBOOTIMG:-}"

# Auto-detect Python virtual environment if not explicitly specified
if [ -z "$PYTHON" ]; then
  if [ -n "$VENV_DIR" ] && [ -x "$VENV_DIR/bin/python3" ]; then
    PYTHON="$VENV_DIR/bin/python3"
  elif [ -x "$SCRIPT_DIR/.venv/bin/python3" ]; then
    VENV_DIR="$SCRIPT_DIR/.venv"
    PYTHON="$VENV_DIR/bin/python3"
  elif [ -x "$SCRIPT_DIR/../.venv/bin/python3" ]; then
    VENV_DIR="$(cd "$SCRIPT_DIR/.." && pwd)/.venv"
    PYTHON="$VENV_DIR/bin/python3"
  else
    PYTHON="$(command -v python3)"
  fi
fi

if [ -n "$VENV_DIR" ] && [ -d "$VENV_DIR/bin" ]; then
  export PATH="$VENV_DIR/bin:$PATH"
fi

export CLANGPDB_AARCH64_PREFIX="${CLANGPDB_AARCH64_PREFIX:-aarch64-linux-gnu-}"

mkdir -p "$OUT_DIR"

# Optionally override embedded mainline FDT blob during build, restoring it on exit
IN_TREE_DTB="$SCRIPT_DIR/Platforms/Coolpad/cpday11Pkg/FdtBlob/mt6789-coolpad-cpday11.dtb"
TMP_FILES=()
RESTORE_DTB=""
cleanup() {
  if [ -n "$RESTORE_DTB" ] && [ -f "$RESTORE_DTB" ]; then
    mv -f "$RESTORE_DTB" "$IN_TREE_DTB"
  fi
  for f in "${TMP_FILES[@]:-}"; do
    [ -n "$f" ] && rm -f "$f"
  done
}
trap cleanup EXIT

if [ -n "$KERNEL_DTB" ]; then
  [ -f "$KERNEL_DTB" ] || { echo "ERROR: KERNEL_DTB not found: $KERNEL_DTB" >&2; exit 1; }
  if ! cmp -s "$KERNEL_DTB" "$IN_TREE_DTB"; then
    RESTORE_DTB="$(mktemp)"
    cp -f "$IN_TREE_DTB" "$RESTORE_DTB"
    cp -f "$KERNEL_DTB" "$IN_TREE_DTB"
  fi
fi

build_target() {
  local target="$1"
  local lower
  lower="$(echo "$target" | tr '[:upper:]' '[:lower:]')"
  echo "=== Building Coolpad CPDAY11 EDK2 ($target) ==="
  (cd "$SCRIPT_DIR" && "$PYTHON" build_uefi.py -d cpday11 -r "$target")

  local fv_dir="$SCRIPT_DIR/Build/cpday11Pkg/${target}_CLANGPDB/FV"
  cp -f "$SCRIPT_DIR/Mu-cpday11.img" "$OUT_DIR/boot_edk2_${lower}.img"
  cp -f "$fv_dir/SILICIUM_UEFI.fd" "$OUT_DIR/SILICIUM_UEFI_${lower}.fd"
  cp -f "$fv_dir/SILICIUM_UEFI.fd-bootshim" "$OUT_DIR/SILICIUM_UEFI_${lower}.fd-bootshim"
  cp -f "$fv_dir/SILICIUM_UEFI.fd-bootshim.lz4" "$OUT_DIR/SILICIUM_UEFI_${lower}.fd-bootshim.lz4"
}

if [ "$#" -eq 0 ]; then
  TARGETS=(RELEASE DEBUG)
else
  TARGETS=("$@")
fi

for t in "${TARGETS[@]}"; do
  build_target "$t"
done

# Pack skeleton Android Vendor Boot Header v4 image (0xd7b7ab1e dtimg-wrapped
# CPDAY11 DTB so stock MediaTek LK populates all runtime mblocks, videolfb,
# consys/wifi/modem/scp before chainloading EDK2 from boot_a/boot_b).
PACK_DTB_IMG="$DTB_IMG"
if [ -z "$PACK_DTB_IMG" ]; then
  SRC_DTB="${KERNEL_DTB:-$IN_TREE_DTB}"
  PACK_DTB_IMG="$OUT_DIR/mt6789-coolpad-cpday11-dtimg.dtb"
  "$PYTHON" - "$SRC_DTB" "$PACK_DTB_IMG" <<'PYEOF'
import struct, sys
dtb = open(sys.argv[1], "rb").read()
hdr_sz, ent_sz = 32, 32
off = hdr_sz + ent_sz
hdr = struct.pack(">8I", 0xD7B7AB1E, off + len(dtb), hdr_sz, ent_sz, 1, hdr_sz, 4096, 0)
ent = struct.pack(">8I", len(dtb), off, 0, 0, 0, 0, 0, 0)
open(sys.argv[2], "wb").write(hdr + ent + dtb)
PYEOF
fi

[ -f "$PACK_DTB_IMG" ] || { echo "ERROR: DTB_IMG not found: $PACK_DTB_IMG" >&2; exit 1; }

MKBOOTIMG_CMD=()
if [ -n "$MKBOOTIMG" ]; then
  MKBOOTIMG_CMD=("$MKBOOTIMG")
elif command -v mkbootimg >/dev/null 2>&1; then
  MKBOOTIMG_CMD=("$(command -v mkbootimg)")
else
  MKBOOTIMG_CMD=("$PYTHON" "$SCRIPT_DIR/Resources/Scripts/mkbootimg.py")
fi

EMPTY_RAMDISK="$(mktemp)"
TMP_FILES+=("$EMPTY_RAMDISK")
printf '' | cpio -H newc -o 2>/dev/null | gzip -9 > "$EMPTY_RAMDISK"

"${MKBOOTIMG_CMD[@]}" \
  --header_version 4 \
  --pagesize 4096 \
  --base 0x40000000 \
  --kernel_offset 0x00008000 \
  --ramdisk_offset 0x26f00000 \
  --tags_offset 0x07c80000 \
  --dtb_offset 0x07c80000 \
  --dtb "$PACK_DTB_IMG" \
  --vendor_ramdisk "$EMPTY_RAMDISK" \
  --vendor_cmdline "" \
  --vendor_boot "$OUT_DIR/vendor_boot_edk2.img"

(
  cd "$OUT_DIR"
  shopt -s nullglob
  files=(boot_edk2_*.img vendor_boot_edk2.img SILICIUM_UEFI_*.fd)
  if [ "${#files[@]}" -gt 0 ]; then
    sha256sum "${files[@]}" > SHA256SUMS
  fi
)

echo "=== Exported Coolpad CPDAY11 EDK2 artifacts to $OUT_DIR ==="
ls -lh "$OUT_DIR"
