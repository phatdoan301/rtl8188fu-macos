// The packets that RtlWifiNative.kext exchanges with RtlWifiDriver.kext. Part of the driver object; the other kext gets a
// pointer from RTL_NATIVE_FN_ATTACH and uses it until RTL_NATIVE_FN_DETACH.
#pragma once
#include <IOKit/IOInterruptEventSource.h>
#include <IOKit/IOLocks.h>
#include <sys/kpi_mbuf.h>
#include "RtlWifiPacketRing.hpp"

struct RtlSpinLock {
    IOSimpleLock *l = nullptr;
    void lock()   { IOSimpleLockLock(l); }
    void unlock() { IOSimpleLockUnlock(l); }
};

struct RtlNativeData {
    // Called by the driver with its gate closed, so it must not wait for any other gate.
    // room = false: packets for macOS are waiting; true: there is room for packets to send again
    typedef void (*Wake)(void *host, bool room);

    RtlSpinLock airLock, hostLock;
    rtl8188f::PacketRing<mbuf_t, 64, RtlSpinLock>  toAir{airLock};       // Ethernet frames, freed by whoever takes them out
    rtl8188f::PacketRing<mbuf_t, 128, RtlSpinLock> toHost{hostLock};
    IOInterruptEventSource *air = nullptr;                               // interruptOccurred() after filling toAir
    Wake  wake = nullptr;                                                // set while attached
    void *host = nullptr;
};
