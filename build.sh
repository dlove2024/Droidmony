#!/bin/sh
# Build the current official main inside CI, including the Kirin JM driver.
set -e
OLD=$PWD
git clone --depth 1 https://github.com/NarYuki/Droidmony.git "$OLD/build/upstream-main"
ln -s "$OLD/build/sysroot" "$OLD/build/upstream-main/build/sysroot"
cd "$OLD/build/upstream-main"
sh build.sh all
cp build/droidmony.apk "$OLD/build/droidmony.apk"