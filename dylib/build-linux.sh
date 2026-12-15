#!/bin/bash
set -uo pipefail
BIN=/tmp/iosbuild/clang+llvm-17.0.6-x86_64-linux-gnu-ubuntu-22.04/bin
SDK=/tmp/iosbuild/sdks/iPhoneOS15.6.sdk
cd "$(dirname "$0")"
COMMON=(-target arm64-apple-ios15.0 -isysroot "$SDK" -fuse-ld=lld -nostdinc++ -isystem /tmp/iosbuild/sdks/iPhoneOS15.6.sdk/usr/include/c++/v1
        -std=c++17 -O2 -fobjc-arc -DNDEBUG -dynamiclib
        -framework Foundation -framework UIKit -framework QuartzCore -framework CoreGraphics -framework CoreFoundation
        -Wno-deprecated-declarations -Wno-unused-function -Wno-unused-variable)
mkdir -p out
echo "== IDKCore.dylib =="
$BIN/clang++ "${COMMON[@]}" -install_name "@executable_path/Frameworks/IDKCore.dylib" \
  -o out/IDKCore.dylib IDKCore/*.cpp IDKCore/*.mm 2>&1 | head -60
echo "== CheckNewDylib =="
$BIN/clang++ "${COMMON[@]}" -install_name "@rpath/CheckNewDylib.framework/CheckNewDylib" \
  -o out/CheckNewDylib IDKCore/*.cpp IDKCore/*.mm 2>&1 | head -60
ls -la out/ 2>/dev/null
