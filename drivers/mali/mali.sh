#!/bin/sh
# CI-only entry point: build the Kirin 990 PanVK variant with clang 20.
set -e
cd "$(dirname "$0")/../.."

sudo apt-get update -q
sudo apt-get install -yq --no-install-recommends wget gnupg ca-certificates
if [ ! -x /usr/bin/clang-20 ]; then
    wget -q https://apt.llvm.org/llvm.sh -O build/llvm-20.sh
    sudo bash build/llvm-20.sh 20 all
fi
sudo apt-get install -yq --no-install-recommends \
    clang-20 lld-20 llvm-20-dev libclang-20-dev \
    libclang-cpp20-dev libclc-20-dev \
    libllvmspirvlib-20-dev llvm-spirv-20 spirv-tools

SYSROOT=${SYSROOT:-$PWD/build/sysroot}
export SYSROOT
if [ ! -d "$SYSROOT/include" ]; then
    sh tools/sysroot.sh
fi
rm -rf "$SYSROOT/cl"
cp -r "$(/usr/bin/clang-20 -print-resource-dir)/include" "$SYSROOT/cl"
export MALI_CLANG=/usr/bin/clang-20
export MALI_CLANGXX=/usr/bin/clang++-20
export LLD=/usr/bin/ld.lld-20

/usr/bin/clang-20 --version | head -1
exec sh drivers/mali/kirin.sh