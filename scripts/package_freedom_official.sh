#!/usr/bin/env bash
set -euo pipefail

SRC_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="$SRC_DIR/output"
WORK="/tmp/freedom_official_pkg"
MK_KDIMG="$SRC_DIR/scripts/mk_kdimg.py"
TARGET_KDIMG="${1:-$OUT/Avalon_Nano3s_Freedom_Official_v0.5.kdimg}"

export PATH="$SRC_DIR/toolchain/Xuantie-900-gcc-linux-5.10.4-glibc-x86_64-V2.6.0/bin:$HOME/xuantie900/Xuantie-900-gcc-linux-5.10.4-glibc-x86_64-V2.6.0/bin:$PATH"

echo "[*] Extracting clean official app & sysimages (Linux ext4 staging for rootfs perms)..."
rm -rf "$WORK" "$OUT/app.ubifs" "$OUT/app.ubi" "$OUT/kdimg_staging"
mkdir -p "$WORK" "$OUT/kdimg_staging"
tar -xzf "$SRC_DIR/resource/app_25012001_85ce93f.tar.gz" -C "$WORK"
tar -xzf "$SRC_DIR/resource/sysimages_2025012001_21e0e59.tar.gz" -C "$OUT"
tar -xzf "$SRC_DIR/resource/tools_2025012201.tar.gz" -C "$OUT"

echo "[*] Installing Freedom OS compiled cg_miner & WebUI into official app tree..."
cp "$SRC_DIR/cg_miner/build/cg_miner" "$WORK/app/release/linux/app/cg_miner"
riscv64-unknown-linux-gnu-strip "$WORK/app/release/linux/app/cg_miner"
chmod 0755 "$WORK/app/release/linux/app/cg_miner"
cp "$SRC_DIR/cg_miner/web/html/dashboard.html" "$WORK/app/release/linux/resource/www/html/dashboard.html"
chmod 0644 "$WORK/app/release/linux/resource/www/html/dashboard.html"
cp "$SRC_DIR/cg_miner/web/html/login.html" "$WORK/app/release/linux/resource/www/html/login.html"
chmod 0644 "$WORK/app/release/linux/resource/www/html/login.html"
cp "$SRC_DIR/cg_miner/web/html/cgpools.html" "$WORK/app/release/linux/resource/www/html/cgpools.html"
chmod 0644 "$WORK/app/release/linux/resource/www/html/cgpools.html"

echo "[*] Building app.ubifs with official NAND geometry (-x zlib -U -F, min_io=2048, leb=126976)..."
mkfs.ubifs -r "$WORK/app" -m 2048 -e 126976 -c 83 -x zlib -U -F -o "$OUT/app.ubifs"

cat > "$OUT/ubinize_app.cfg" << 'EOF'
[ubi_app_part]
mode=ubi
image=app.ubifs
vol_id=0
vol_size=10MiB
vol_type=dynamic
vol_name=ubi_app_part
vol_flags=autoresize
EOF

cd "$OUT"
ubinize -o "$OUT/app.ubi" -m 2048 -p 128KiB -s 2048 "$OUT/ubinize_app.cfg"

echo "[*] Generating official KDIMG manifest matching genimage-spinand.cfg..."
cp "$OUT/sysimages/fn_u-boot-spl.bin" "$OUT/kdimg_staging/uboot_spl.bin"
cp "$OUT/sysimages/fn_ug_u-boot.bin"  "$OUT/kdimg_staging/uboot.bin"
cp "$OUT/sysimages/spinand.env"       "$OUT/kdimg_staging/uboot_env.bin"
cp "$OUT/sysimages/rtt_system.bin"    "$OUT/kdimg_staging/rtt.bin"
cp "$OUT/sysimages/linux_system.bin"  "$OUT/kdimg_staging/linux.bin"
cp "$OUT/sysimages/rootfs.ubi"        "$OUT/kdimg_staging/rootfs_ubi.bin"
cp "$OUT/app.ubi"                     "$OUT/kdimg_staging/app_ubi.bin"

cat > "$OUT/kdimg_staging/kdimg_manifest.json" << 'EOF'
{
    "version": "v1.1.0",
    "chip": "K230",
    "model": "K230_nano3",
    "partitions": [
        {"name": "uboot_spl_a", "file": "uboot_spl.bin", "flash_addr": "0x00000000", "mtd_sz": "0x00000000", "flash_sz": "0x00080000"},
        {"name": "uboot_spl_b", "file": "uboot_spl.bin", "flash_addr": "0x00080000", "mtd_sz": "0x00000000", "flash_sz": "0x00080000"},
        {"name": "uboot_a",     "file": "uboot.bin",     "flash_addr": "0x00100000", "mtd_sz": "0x00000000", "flash_sz": "0x00200000"},
        {"name": "uboot_b",     "file": "uboot.bin",     "flash_addr": "0x00300000", "mtd_sz": "0x00000000", "flash_sz": "0x00200000"},
        {"name": "uboot_env_a", "file": "uboot_env.bin", "flash_addr": "0x00500000", "mtd_sz": "0x00000000", "flash_sz": "0x00080000"},
        {"name": "uboot_env_b", "file": "uboot_env.bin", "flash_addr": "0x00580000", "mtd_sz": "0x00000000", "flash_sz": "0x00080000"},
        {"name": "rtt",         "file": "rtt.bin",       "flash_addr": "0x00600000", "mtd_sz": "0x00000000", "flash_sz": "0x00400000"},
        {"name": "linux",       "file": "linux.bin",     "flash_addr": "0x00A00000", "mtd_sz": "0x00000000", "flash_sz": "0x00800000"},
        {"name": "rootfs_ubi",  "file": "rootfs_ubi.bin","flash_addr": "0x01200000", "mtd_sz": "0x03000000", "flash_sz": "0x02C00000"},
        {"name": "app_ubi",     "file": "app_ubi.bin",   "flash_addr": "0x04200000", "mtd_sz": "0x00E00000", "flash_sz": "0x00C00000"}
    ]
}
EOF

python3 "$MK_KDIMG" pack "$OUT/kdimg_staging/kdimg_manifest.json" -o "$TARGET_KDIMG"
python3 "$MK_KDIMG" verify "$TARGET_KDIMG"

rm -rf "$WORK"
ls -lh "$TARGET_KDIMG"
