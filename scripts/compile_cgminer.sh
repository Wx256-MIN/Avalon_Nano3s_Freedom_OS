#!/usr/bin/env bash
set -euo pipefail

SRC_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$SRC_DIR/cg_miner/build"

export PATH="$SRC_DIR/toolchain/Xuantie-900-gcc-linux-5.10.4-glibc-x86_64-V2.6.0/bin:$HOME/cmake/cmake-3.30.5-linux-x86_64/bin:$HOME/xuantie900/Xuantie-900-gcc-linux-5.10.4-glibc-x86_64-V2.6.0/bin:$PATH"

echo "[*] Repo Root: $SRC_DIR"
echo "[*] CMake:     $(command -v cmake)"
echo "[*] Cross GCC: $(command -v riscv64-unknown-linux-gnu-gcc)"

mkdir -p "$BUILD_DIR"
cd "$BUILD_DIR"
rm -rf "$BUILD_DIR"/*

CC=riscv64-unknown-linux-gnu-gcc CXX=riscv64-unknown-linux-gnu-g++ cmake .. -DAVALON_CPU=k230 -DFW_VERSION=50 -DRELEASE_LVL=2
make -j"$(nproc)"
ls -lh "$BUILD_DIR/cg_miner"
file "$BUILD_DIR/cg_miner" || true
