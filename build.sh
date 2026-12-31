#!/bin/sh
# Build the current official main inside CI, including the Kirin JM driver.
set -e
OLD=$PWD
git clone --depth 1 https://github.com/NarYuki/Droidmony.git "$OLD/build/upstream-main"
mkdir -p "$OLD/build/upstream-main/build/chip"
ln -s "$OLD/build/sysroot" "$OLD/build/upstream-main/build/sysroot"
ln -s "$OLD/build/vulkan.tu.so" "$OLD/build/upstream-main/build/vulkan.tu.so"
ln -s "$OLD/build/vulkan.mali.so" "$OLD/build/upstream-main/build/vulkan.mali.so"
ln -s "$OLD/build/chip/libhuks_ca_hdi.z.so" "$OLD/build/upstream-main/build/chip/libhuks_ca_hdi.z.so"
if [ -d "$OLD/build/libdrm" ]; then
    ln -s "$OLD/build/libdrm" "$OLD/build/upstream-main/build/libdrm"
fi
if [ -d "$OLD/build/gles" ]; then
    ln -s "$OLD/build/gles" "$OLD/build/upstream-main/build/gles"
fi
cd "$OLD/build/upstream-main"
sh drivers/mali/kirin.sh
sh build.sh all
cp build/droidmony.apk "$OLD/build/droidmony.apk"