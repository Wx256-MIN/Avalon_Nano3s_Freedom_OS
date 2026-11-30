#!/usr/bin/env bash
set -euo pipefail

export PATH="$HOME/cmake/cmake-3.30.5-linux-x86_64/bin:$HOME/xuantie900/Xuantie-900-gcc-linux-5.10.4-glibc-x86_64-V2.6.0/bin:$PATH"

SRC_DIR="/mnt/c/Users/NIVYAPRINT/Downloads/Avalon_Nano3s_official"
BUILD_DIR="$SRC_DIR/cg_miner/build"

echo "[*] CMake: $(which cmake)"
echo "[*] Cross GCC: $(which riscv64-unknown-linux-gnu-gcc)"

mkdir -p "$BUILD_DIR"
cd "$BUILD_DIR"
rm -rf "$BUILD_DIR"/*

CC=riscv64-unknown-linux-gnu-gcc CXX=riscv64-unknown-linux-gnu-g++ cmake .. -DAVALON_CPU=k230 -DFW_VERSION=30 -DRELEASE_LVL=2
make -j"$(nproc)"
ls -lh "$BUILD_DIR/cg_miner"
file "$BUILD_DIR/cg_miner" || true
