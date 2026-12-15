#!/bin/bash
# Builds the two flavours of the IDK core dylib.
#   IDKCore.dylib     -> install name @executable_path/Frameworks/IDKCore.dylib
#                        (for ESign/Feather "inject dylib")
#   CheckNewDylib     -> install name @rpath/CheckNewDylib.framework/CheckNewDylib
#                        (drop-in replacement of the shipped guard framework:
#                         zero Mach-O edits, zero new files, invisible to any
#                         image-list whitelist)
set -euo pipefail

cd "$(dirname "$0")"

SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
SRC=(IDKCore/*.cpp IDKCore/*.mm)
COMMON=(
  -arch arm64
  -miphoneos-version-min=15.0
  -isysroot "$SDK"
  -std=c++17
  -O2
  -fobjc-arc
  -fmodules
  -DNDEBUG
  -dynamiclib
  -framework Foundation
  -framework UIKit
  -framework QuartzCore
  -Wno-deprecated-declarations
  -Wno-unused-function
)

mkdir -p out

echo "== building IDKCore.dylib =="
xcrun --sdk iphoneos clang++ "${COMMON[@]}" \
  -install_name "@executable_path/Frameworks/IDKCore.dylib" \
  -o out/IDKCore.dylib "${SRC[@]}"

echo "== building camouflaged guard =="
xcrun --sdk iphoneos clang++ "${COMMON[@]}" \
  -install_name "@rpath/CheckNewDylib.framework/CheckNewDylib" \
  -o out/CheckNewDylib "${SRC[@]}"

echo "== results =="
for f in out/IDKCore.dylib out/CheckNewDylib; do
  echo "--- $f"
  file "$f"
  xcrun --sdk iphoneos otool -D "$f" || true
  ls -la "$f"
done
