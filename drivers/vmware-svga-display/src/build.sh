#!/bin/bash
# builds VMwareSVGAFB.kext (x86_64) against the SDK's Kernel.framework headers, the same way as AnathemaFB/build.sh
set -e
cd "$(dirname "$0")"
SDK=${SDK:-$(xcrun --sdk macosx --show-sdk-path)}; H=$SDK/System/Library/Frameworks/Kernel.framework/Headers
CLANGXX=${CLANGXX:-clang++}
F="-arch x86_64 -isysroot $SDK -mkernel -fno-builtin -nostdinc -I$H -DKERNEL -DKERNEL_PRIVATE -DAPPLE -DNeXT -mmacosx-version-min=12.0 -O2 -Wall -Wno-deprecated-declarations -Wno-sign-conversion -Wno-implicit-int-conversion -Wno-shorten-64-to-32 -Wno-inconsistent-missing-override"
CXX="-fapple-kext -std=gnu++17 -fno-rtti -fno-exceptions -fno-common -fno-stack-protector -Wno-unused-parameter"
$CLANGXX $F $CXX -c VMwareSVGAFB.cpp -o VMwareSVGAFB.o
$CLANGXX -arch x86_64 -isysroot "$SDK" -mmacosx-version-min=12.0 -nostdlib -Xlinker -kext -Xlinker -export_dynamic VMwareSVGAFB.o -o VMwareSVGAFB
rm -rf VMwareSVGAFB.kext && mkdir -p VMwareSVGAFB.kext/Contents/MacOS
cp Info.plist VMwareSVGAFB.kext/Contents/ && cp VMwareSVGAFB VMwareSVGAFB.kext/Contents/MacOS/
rm -f ./*.o VMwareSVGAFB
