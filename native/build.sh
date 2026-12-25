#!/bin/bash
# Builds the experimental native Wi-Fi kext for the macOS version this Mac is running.
# Output: build/native/RtlWifiNative.kext. Nothing is installed.
set -euo pipefail
cd "$(dirname "$0")/.."
OUT=build/native
KEXT=$OUT/RtlWifiNative.kext
SDK=MacKernelSDK
[ -d "$SDK/Headers" ] || { echo "MacKernelSDK is missing (see README)"; exit 1; }

python3 native/tools/gen_headers.py
rm -rf "$KEXT"
mkdir -p "$KEXT/Contents/MacOS" "$OUT/obj"

# Two functions Apple added after MacKernelSDK's copy of this header was made
OVERLAY=$OUT/obj/include/IOKit/network
mkdir -p "$OVERLAY"
sed -E -e 's/OSMetaClassDeclareReservedUnused\( *IONetworkController, *6\);/virtual mbuf_t allocatePacketNoWait(UInt32 size);/' \
       -e 's/OSMetaClassDeclareReservedUnused\( *IONetworkController, *7\);/virtual IOReturn setHardwareAssists(UInt32 assists, UInt32 mask);/' \
    "$SDK/Headers/IOKit/network/IONetworkController.h" > "$OVERLAY/IONetworkController.h"

FLAGS=(-arch x86_64 -mkernel -nostdinc -fno-builtin -fno-common -mmacosx-version-min=15.0 -O2 -g
       -DKERNEL -DKERNEL_PRIVATE -D__PRIVATE_SPI__ -DDRIVER_PRIVATE -DAPPLE -DNeXT -isystem "$OUT/obj/include" -isystem "$SDK/Headers" -Wall -Wextra)
clang++ -std=gnu++17 "${FLAGS[@]}" -fapple-kext -fno-exceptions -fno-rtti -Wno-unused-parameter -Wno-overloaded-virtual \
    -Wno-inconsistent-missing-override -Inative/include -c native/src/RtlWifiNative.cpp -o "$OUT/obj/RtlWifiNative.o"
cat > "$OUT/obj/info.c" <<'C'
#include <mach/mach_types.h>
#include <mach/kmod.h>
extern kern_return_t _start(kmod_info_t *ki, void *data);
extern kern_return_t _stop(kmod_info_t *ki, void *data);
__attribute__((visibility("default"))) KMOD_EXPLICIT_DECL(io.github.azizmaliz3.RtlWifiNative, "0.2.1", _start, _stop)
__private_extern__ kmod_start_func_t *_realmain = 0;
__private_extern__ kmod_stop_func_t *_antimain = 0;
__private_extern__ int _kext_apple_cc = __APPLE_CC__;
C
clang -std=gnu11 "${FLAGS[@]}" -c "$OUT/obj/info.c" -o "$OUT/obj/info.o"
clang++ -arch x86_64 -mmacosx-version-min=15.0 -Xlinker -kext -nostdlib "$OUT/obj/RtlWifiNative.o" "$OUT/obj/info.o" \
    -L"$SDK/Library/x86_64" -lkmod -o "$KEXT/Contents/MacOS/RtlWifiNative"
cp native/Info.plist "$KEXT/Contents/Info.plist"
plutil -lint "$KEXT/Contents/Info.plist"
python3 native/tools/check_kext.py "$KEXT/Contents/MacOS/RtlWifiNative"
