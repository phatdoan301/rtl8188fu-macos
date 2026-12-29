#include "RtlWifiNative.hpp"
#include <libkern/OSAtomic.h>

// The class layouts are generated from one macOS build and are wrong on any other, so start() accepts only that one.
#include "KernelBuild.inc"
extern "C" const char version[];

#define LOG(fmt, ...) IOLog("RtlWifiNative: " fmt "\n", ##__VA_ARGS__)

static void put32(void *p, unsigned offset, uint32_t v) { memcpy(static_cast<uint8_t *>(p) + offset, &v, 4); }
static void put16(void *p, unsigned offset, uint16_t v) { memcpy(static_cast<uint8_t *>(p) + offset, &v, 2); }
static uint32_t get32(const void *p, unsigned offset) {
    uint32_t v;
    memcpy(&v, static_cast<const uint8_t *>(p) + offset, 4);
    return v;
}

template <class T> static void releaseRef(T *&p) {
    if (p) reinterpret_cast<OSObject *>(p)->release();
    p = nullptr;
}

// ---------------------------------------------------------------- controller

#define super IO80211Controller
OSDefineMetaClassAndStructors(RtlWifiNative, IO80211Controller)

IOService *RtlWifiNative::probe(IOService *provider, SInt32 *score) {
    if (!strnstr(const_cast<char *>(version), kSupportedXnu, 256)) {
        LOG("built for %s, not for this macOS: staying off", kSupportedXnu);
        return nullptr;
    }
    return super::probe(provider, score);
}

bool RtlWifiNative::createWorkQueue() {
    if (!fWorkQueue) fWorkQueue = IO80211WorkQueue::workQueue();
    return fWorkQueue != nullptr;
}

// IO80211Controller::start panics without a fault reporter and logs through getLogger() from its first lines,
// so both must exist before it runs. The option values are those Apple's own drivers use.
bool RtlWifiNative::createLogging() {
    const char *bundle = "io.github.azizmaliz3.RtlWifiNative";
    auto *pipe = static_cast<CCPipeOptions *>(IOMallocZero(sizeof(CCPipeOptions)));
    auto *stream = static_cast<CCStreamOptions *>(IOMallocZero(sizeof(CCStreamOptions)));
    bool ok = false;
    if (pipe && stream) {
        pipe->dataType = 1;
        pipe->size = 0x1000;
        pipe->notifySize = 0x666;
        pipe->notifyThreshold = 1000;
        strlcpy(pipe->fileName, "RtlWifiNative_Logs", sizeof(pipe->fileName));
        strlcpy(pipe->name, "rtlwifi", sizeof(pipe->name));
        strlcpy(pipe->directory, "WiFi", sizeof(pipe->directory));
        pipe->policy = 0x200080000ULL;
        fLogPipe = CCPipe::withOwnerNameCapacity(this, bundle, "DriverLogs", pipe);

        stream->level = 5;
        stream->consoleLevel = 1;
        strlcpy(stream->name, "rtlwifi", sizeof(stream->name));
        OSObject *log = fLogPipe
            ? CCStream::withPipeAndName(reinterpret_cast<CCPipe *>(fLogPipe), "loggerstream", stream) : nullptr;
        if (log && OSMetaClassBase::safeMetaCast(log, CCLogStream::metaClass)) fLogStream = reinterpret_cast<CCLogStream *>(log);
        else if (log) log->release();

        bzero(pipe, sizeof(*pipe));
        pipe->type = 0x200000001ULL;
        pipe->dataType = 2;
        pipe->size = 0x40;
        strlcpy(pipe->fileName, "StateSnapshots", sizeof(pipe->fileName));
        strlcpy(pipe->name, "0", sizeof(pipe->name));
        strlcpy(pipe->directory, "WiFi", sizeof(pipe->directory));
        fSnapshotPipe = CCPipe::withOwnerNameCapacity(this, bundle, "StateSnapshots", pipe);

        bzero(stream, sizeof(*stream));
        stream->type = 1;
        stream->level = stream->consoleLevel = 0xffffffff;
        OSObject *fault = fSnapshotPipe
            ? CCStream::withPipeAndName(reinterpret_cast<CCPipe *>(fSnapshotPipe), "FaultReporter", stream) : nullptr;
        if (fault && OSMetaClassBase::safeMetaCast(fault, CCDataStream::metaClass)) fFaultStream = reinterpret_cast<CCDataStream *>(fault);
        else if (fault) fault->release();

        OSObject *reporter = fFaultStream ? CCFaultReporter::withStreamWorkloop(fFaultStream, fWorkQueue) : nullptr;
        if (reporter) {                                          // the wrapper keeps its own reference
            fFaultReporter = IO80211FaultReporter::allocWithParams(reinterpret_cast<CCFaultReporter *>(reporter));
            reporter->release();
        }
        ok = fLogStream && fFaultReporter;
    }
    if (ok) {
        OSObject *pipes[] = { fLogPipe, fSnapshotPipe };
        for (OSObject *p : pipes) {        // CCPipe::startPipe is virtual
            typedef bool (*StartPipe)(OSObject *);
            (*reinterpret_cast<StartPipe **>(p))[kStartPipeSlot](p);
        }
    }
    if (pipe) IOFree(pipe, sizeof(*pipe));
    if (stream) IOFree(stream, sizeof(*stream));
    return ok;
}

// IONetworkController::start sets a policy on the work loop's thread unless the provider has the same work loop.
// IO80211WorkQueue::getThread() always returns null, so with different ones the Mac panics.
bool RtlWifiNative::shareWorkQueue(bool share) {
    fNub->callPlatformFunction(RTL_NATIVE_FN_WORKLOOP, true, share ? fWorkQueue : nullptr, nullptr, nullptr, nullptr);
    return !share || (getWorkLoop() == fWorkQueue && fNub->getWorkLoop() == fWorkQueue);
}

// The interface needs a power parent that supplies kIOPMPowerOn, or it stays in state 0 and every ioctl on enX waits for
// ever (0.1.4). Apple's driver makes its controller that parent. RtlWifiDriver did not supply it, so this one hangs off the
// root domain and asks for nothing. It registers its states only after the interface is set up, so power comes last.
static IOPMPowerState kPowerStates[2] = {
    { kIOPMPowerStateVersion1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
    { kIOPMPowerStateVersion1, kIOPMPowerOn | kIOPMDeviceUsable, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
};

bool RtlWifiNative::start(IOService *provider) {
    fNub = provider;
    fPowerOn = true;
    strlcpy(fCountry, "US", sizeof(fCountry));
    if (provider->callPlatformFunction(RTL_NATIVE_FN_MAC, true, fMac, nullptr, nullptr, nullptr) != kIOReturnSuccess ||
        (fMac[0] & 1)) {
        LOG("no usable MAC address");
        return false;
    }
    wcl::makeSeparateMac(fMac);
    setStationMac(fMac);
    fScan = static_cast<RtlNativeBssList *>(IOMallocZero(sizeof(RtlNativeBssList)));
    fScanCall = thread_call_allocate(&RtlWifiNative::scanThread, this);
    fWork = static_cast<RtlNativeJoin *>(IOMallocZero(sizeof(RtlNativeJoin)));
    fLinkCall = thread_call_allocate(&RtlWifiNative::linkThread, this);
    fRadio = IOLockAlloc();
    if (!fScan || !fScanCall || !fWork || !fLinkCall || !fRadio || !createWorkQueue() || !createLogging()) {
        LOG("cannot set up logging");
        return false;
    }
    if (!shareWorkQueue(true)) {
        LOG("RtlWifiDriver does not share the work queue: it is too old for this kext");
        shareWorkQueue(false);
        return false;
    }
    setProperty("DriverKitDriver", kOSBooleanFalse);
    LOG("starting the Wi-Fi controller");
    if (!super::start(provider)) {
        LOG("IO80211Controller::start failed");
        shareWorkQueue(false);
        return false;
    }
    // From here Apple's timers, log pipes and work queues are running. Taking a half-started card apart is what panicked
    // 0.1.2, so on failure it stays loaded and idle until the next reboot.
    if (!joinPowerTree()) LOG("cannot join the power tree: macOS will not be able to turn the card on");
    if (!createWifiInterface()) {
        LOG("cannot create the Wi-Fi interface: staying idle until the next reboot");
        quiesce();
        return true;
    }
    fWorkQueue->runAction(&RtlWifiNative::postPowerGated, this, nullptr, nullptr, nullptr, nullptr);
    setProperty("CoreWiFiDriverReadyKey", "true");
    registerService();
    if (registerPowerDriver(this, kPowerStates, 2) != kIOReturnSuccess) LOG("cannot supply power to the interface");
    makeUsable();
    fIface->deferBSDAttach(false);                               // now the network interface (enX) may appear
    LOG("ready");
    return true;
}

bool RtlWifiNative::joinPowerTree() {
    PMinit();                                                    // does nothing if IONetworkController has done it
    if (inPlane(gIOPowerPlane)) return true;
    IOService *root = reinterpret_cast<IOService *>(getPMRootDomain());
    return root && root->addPowerChild(this) == kIOReturnSuccess;
}

// The default looks for a parent further up and used to choose RtlWifiDriver
void RtlWifiNative::joinPMtree(IOService *child) {
    if (child) addPowerChild(child);
}

IOReturn RtlWifiNative::setPowerState(unsigned long state, IOService *) {
    fAsleep = state == 0;
    if (fAsleep) fScanAborted = true;
    LOG("power state %lu", state);
    return kIOPMAckImplied;
}

bool RtlWifiNative::createWifiInterface() {
    fIface = OSTypeAlloc(RtlWifiNativeInterface);
    return fIface && fIface->setUp(this) && fIface->attach(this) && attachInterface(fIface, this) && fIface->start(this);
}

void RtlWifiNative::quiesce() {
    fStopping = true;
    fScanAborted = true;
}

// Early, because stop() runs with the work queue's gate closed: a thread must not be about to wait for it by then
bool RtlWifiNative::willTerminate(IOService *provider, IOOptionBits options) {
    quiesce();
    return super::willTerminate(provider, options);
}

// Twice: a thread that is running may have scheduled itself once more
void RtlWifiNative::drain(thread_call_t call) {
    for (int i = 0; call && i < 2; i++)
        if (thread_call_cancel_wait(call)) release();            // it will not run: drop its reference
}

void RtlWifiNative::stop(IOService *provider) {
    quiesce();
    drain(fScanCall);
    drain(fLinkCall);
    super::stop(provider);
    shareWorkQueue(false);
}

void RtlWifiNative::free() {
    if (fScanCall) {
        thread_call_cancel_wait(fScanCall);
        thread_call_free(fScanCall);
        fScanCall = nullptr;
    }
    if (fLinkCall) {
        thread_call_cancel_wait(fLinkCall);
        thread_call_free(fLinkCall);
        fLinkCall = nullptr;
    }
    if (fRadio) IOLockFree(fRadio);
    fRadio = nullptr;
    if (fWork) IOFree(fWork, sizeof(*fWork));
    fWork = nullptr;
    if (fScan) IOFree(fScan, sizeof(*fScan));
    fScan = nullptr;
    releaseRef(fIface);
    releaseRef(fFaultReporter);
    releaseRef(fFaultStream);
    releaseRef(fLogStream);
    releaseRef(fSnapshotPipe);
    releaseRef(fLogPipe);
    super::free();                                               // fWorkQueue is never released: IO80211Family keeps a
                                                                 // global pointer to the first queue ever made
}

IOReturn RtlWifiNative::getHardwareAddress(IOEthernetAddress *address) {
    memcpy(address->bytes, fMac, 6);
    return kIOReturnSuccess;
}

static IOReturn versionString(apple80211_version_data *data, const char *text) {
    if (!data) return kIOReturnBadArgument;
    const size_t n = strlen(text);
    put32(data, 0, 1);
    put16(data, 4, static_cast<uint16_t>(n));
    memcpy(reinterpret_cast<char *>(data) + 6, text, n + 1);
    return kIOReturnSuccess;
}

IOReturn RtlWifiNative::getDRIVER_VERSION(IO80211SkywalkInterface *, apple80211_version_data *data) {
    return versionString(data, "RtlWifiNative 0.3");
}

IOReturn RtlWifiNative::getHARDWARE_VERSION(IO80211SkywalkInterface *, apple80211_version_data *data) {
    return versionString(data, "RTL8188FU");
}

IOReturn RtlWifiNative::getCARD_CAPABILITIES(IO80211SkywalkInterface *, apple80211_capability_data *data) {
    if (!data) return kIOReturnBadArgument;
    // AES, AES-CCM, power management | short slot, short preamble, WPA2 | WME, short GI at 20 MHz
    // Byte 5, 0x40: scans end with an event. Without it Apple80211Scan does not wait, asks for the results at once
    // and fails, so System Settings lists no network. Apple's driver always sets it.
    static const uint8_t caps[20] = { 0x4c, 0x46, 0x0a, 0, 0, 0x40 };
    put32(data, 0, 1);
    memcpy(reinterpret_cast<uint8_t *>(data) + 4, caps, sizeof(caps));
    return kIOReturnSuccess;
}

IOReturn RtlWifiNative::getPOWER(IO80211SkywalkInterface *, apple80211_power_data *data) {
    if (!data) return kIOReturnBadArgument;
    put32(data, 0, 1);
    put32(data, 4, 1);
    put32(data, 8, fPowerOn);
    return kIOReturnSuccess;
}

IOReturn RtlWifiNative::setPOWER(IO80211SkywalkInterface *, apple80211_power_data *data) {
    if (!data || get32(data, 4) == 0) return kIOReturnBadArgument;
    const bool on = get32(data, 8) != 0;
    if (on == fPowerOn) return kIOReturnSuccess;
    LOG("power %s", on ? "on" : "off");
    fPowerOn = on;
    if (!on) fScanAborted = true;
    if (fIface) fWorkQueue->runAction(&RtlWifiNative::postPowerGated, this, nullptr, nullptr, nullptr, nullptr);
    return kIOReturnSuccess;
}

IOReturn RtlWifiNative::getCOUNTRY_CODE(IO80211SkywalkInterface *, apple80211_country_code_data *data) {
    if (!data) return kIOReturnBadArgument;
    put32(data, 0, 1);
    memcpy(reinterpret_cast<uint8_t *>(data) + 4, fCountry, 3);
    return kIOReturnSuccess;
}

IOReturn RtlWifiNative::setCOUNTRY_CODE(IO80211SkywalkInterface *, apple80211_country_code_data *data) {
    if (!data) return kIOReturnBadArgument;
    const char *cc = reinterpret_cast<const char *>(data) + 4;
    if (cc[0] < 'A' || cc[0] > 'Z' || cc[1] < 'A' || cc[1] > 'Z') return kIOReturnBadArgument;
    fCountry[0] = cc[0];
    fCountry[1] = cc[1];
    return kIOReturnSuccess;
}

IOReturn RtlWifiNative::postPowerGated(OSObject *owner, void *, void *, void *, void *) {
    auto *me = static_cast<RtlWifiNative *>(owner);
    if (me->fStopping) return kIOReturnAborted;
    if (!me->fPowerOn && me->fJoined) me->leaveNetwork();
    me->postMessage(me->fIface, wcl::kMsgPowerChanged, nullptr, 0, true);
    return kIOReturnSuccess;
}

// ---------------------------------------------------------------- scanning

// Called on the work queue. The radio is busy for seconds, so the scan itself runs on its own thread.
IOReturn RtlWifiNative::startScan(const void *request) {
    if (!request) return kIOReturnBadArgument;
    if (!fPowerOn || fStopping || fAsleep) return kIOReturnNotReady;
    if (!OSCompareAndSwap(0, 1, &fScanBusy)) return kIOReturnBusy;
    fScanMask = wcl::scanChannelMask(request);
    fScanAborted = false;
    retain();
    if (thread_call_enter(fScanCall)) release();                 // cannot be pending while fScanBusy was 0
    return kIOReturnSuccess;
}

void RtlWifiNative::abortScan() { fScanAborted = true; }

void RtlWifiNative::scanThread(thread_call_param_t owner, thread_call_param_t) {
    auto *me = static_cast<RtlWifiNative *>(owner);
    me->scanWork();
    me->release();
}

void RtlWifiNative::scanWork() {
    IOReturn result = kIOReturnSuccess;
    fScan->count = 0;
    // One channel at a time: an abort takes effect quickly and the USB driver can move data in between
    for (uint32_t ch = 1; ch <= 13 && !fScanAborted && !fStopping; ch++) {
        if (!(fScanMask & (1u << ch))) continue;
        IOLockLock(fRadio);
        result = fNub->callPlatformFunction(RTL_NATIVE_FN_SCAN, true, fScan,
                                            reinterpret_cast<void *>(static_cast<uintptr_t>(1u << ch)), nullptr, nullptr);
        IOLockUnlock(fRadio);
        if (fJoined && !fScanAborted && !fStopping) IOSleep(200);  // back on our channel: let the data through
        if (result != kIOReturnSuccess) break;
        if (!fStopping) fWorkQueue->runAction(&RtlWifiNative::postScanGated, this, nullptr, nullptr, nullptr, nullptr);
    }
    if (fScanAborted) result = kIOReturnAborted;
    fScanBusy = 0;                                               // before "done": the reply may start the next scan
    if (!fStopping) fWorkQueue->runAction(&RtlWifiNative::postScanGated, this, &result, nullptr, nullptr, nullptr);
}

// Without a result: reports the networks heard on the last channel. With one: ends the scan.
IOReturn RtlWifiNative::postScanGated(OSObject *owner, void *result, void *, void *, void *) {
    auto *me = static_cast<RtlWifiNative *>(owner);
    if (me->fStopping) return kIOReturnAborted;                  // the interface may have stopped while this waited
    if (result) {
        uint32_t status = *static_cast<IOReturn *>(result) == kIOReturnSuccess ? 0 : 1;
        me->postMessage(me->fIface, wcl::kMsgScanDone, &status, sizeof(status), true);
        return kIOReturnSuccess;
    }
    auto *message = static_cast<uint8_t (*)[wcl::kMaxScanResult]>(IOMallocZero(wcl::kMaxScanResult));
    if (!message) return kIOReturnNoMemory;
    for (uint32_t i = 0; i < me->fScan->count && i < RTL_NATIVE_MAX_BSS; i++) {
        const uint32_t n = wcl::encodeScanResult(me->fScan->bss[i], *message);
        if (n) me->postMessage(me->fIface, wcl::kMsgScanResult, *message, n, true);
    }
    IOFree(message, wcl::kMaxScanResult);
    return kIOReturnSuccess;
}

// ---------------------------------------------------------------- joining

// These three are called on the work queue. Joining takes seconds, so linkWork() does it on its own thread.
IOReturn RtlWifiNative::startJoin(const void *request) {
    if (!request) return kIOReturnBadArgument;
    if (!fPowerOn || fStopping || fAsleep) return kIOReturnNotReady;
    if (!wcl::parseJoin(request, &fRequest)) {
        LOG("cannot join: only open and WPA2 personal networks on 2.4 GHz work (security 0x%x, key type %u, length %u)",
            get32(request, 0x14), get32(request, 0x48), get32(request, 0x44));
        return kIOReturnUnsupported;
    }
    memcpy(fRequest.mac, fStationMac, sizeof(fRequest.mac));
    fScanAborted = true;
    fTurn++;
    fLinkOps |= kJoin;
    wakeLinkWork(0);
    return kIOReturnSuccess;
}

void RtlWifiNative::abortJoin() {
    fTurn++;
    fLinkOps = kLeave;
    wakeLinkWork(0);
    postMessage(fIface, wcl::kMsgJoinAborted, nullptr, 0, true);
}

void RtlWifiNative::leaveNetwork() {
    fTurn++;
    fLinkOps = kLeave;
    wakeLinkWork(0);
    postLostGated(this, nullptr, nullptr, nullptr, nullptr);
}

void RtlWifiNative::wakeLinkWork(uint32_t seconds) {
    if (fStopping) return;
    uint64_t when;
    clock_interval_to_deadline(seconds, kSecondScale, &when);
    retain();
    if (thread_call_enter_delayed(fLinkCall, when)) release();   // was pending already: that one keeps its reference
}

void RtlWifiNative::linkThread(thread_call_param_t owner, thread_call_param_t) {
    auto *me = static_cast<RtlWifiNative *>(owner);
    IOLockLock(me->fRadio);
    me->linkWork();
    IOLockUnlock(me->fRadio);
    if (me->fJoined) me->wakeLinkWork(1);                        // look after the link
    me->release();
}

void RtlWifiNative::linkWork() {
    uint32_t ops = 0, turn = 0;
    if (fStopping) return;
    fWorkQueue->runAction(&RtlWifiNative::takeLinkGated, this, &ops, &turn, nullptr, nullptr);
    if (ops & kLeave) driver(RTL_NATIVE_FN_LEAVE);
    if (ops & kJoin) {
        const IOReturn r = driver(RTL_NATIVE_FN_JOIN, fWork);
        bzero(fWork->pmk, sizeof(fWork->pmk));
        LOG("join: 0x%x, stage %u", r, fWork->stage);
        const bool wanted = !fStopping &&
            fWorkQueue->runAction(&RtlWifiNative::postJoinGated, this, &turn, nullptr, nullptr, nullptr) == kIOReturnSuccess;
        if (!wanted && r == kIOReturnSuccess) driver(RTL_NATIVE_FN_LEAVE);
    } else if (fJoined && driver(RTL_NATIVE_FN_LINKED, &fLink) != kIOReturnSuccess && !fStopping) {
        fWorkQueue->runAction(&RtlWifiNative::postLostGated, this, nullptr, nullptr, nullptr, nullptr);
    }
}

IOReturn RtlWifiNative::takeLinkGated(OSObject *owner, void *ops, void *turn, void *, void *) {
    auto *me = static_cast<RtlWifiNative *>(owner);
    *static_cast<uint32_t *>(ops) = me->fLinkOps;
    *static_cast<uint32_t *>(turn) = me->fTurn;
    if (me->fLinkOps & kJoin) {
        *me->fWork = me->fRequest;
        bzero(me->fRequest.pmk, sizeof(me->fRequest.pmk));
    }
    me->fLinkOps = 0;
    return kIOReturnSuccess;
}

// Tells macOS how the attempt ended. The order matters: WCL panics if the join completes before it has seen the link
// come up and read the network with getWCL_BSS_INFO.
IOReturn RtlWifiNative::postJoinGated(OSObject *owner, void *turn, void *, void *, void *) {
    auto *me = static_cast<RtlWifiNative *>(owner);
    if (me->fStopping || *static_cast<uint32_t *>(turn) != me->fTurn) return kIOReturnAborted;
    const RtlNativeJoin &j = *me->fWork;
    wcl::ConnectEvent done = {};
    memcpy(done.tried[0].bssid, j.bssid, 6);
    if (j.stage != kRtlJoinDone) {
        if (j.stage == kRtlJoinNoKeys) {
            wcl::SupplicantEvent keys = wcl::keysFailed();
            me->postMessage(me->fIface, wcl::kMsgSupplicant, &keys, sizeof(keys), true);
        }
        done.status = j.stage == kRtlJoinNoKeys ? wcl::kStatusHandshakeTimeout : wcl::kStatusFailed;
        done.tried[0].status = done.status;
        me->postMessage(me->fIface, wcl::kMsgConnectDone, &done, sizeof(done), true);
        return kIOReturnSuccess;
    }
    me->fBss = j.bss;
    me->fLink = { j.bss.rssiDbm, 0, -1 };
    me->fJoined = true;
    wcl::AssocEvent assoc = {};
    assoc.authenticated = 1;
    memcpy(assoc.bssid, j.bssid, 6);
    me->postMessage(me->fIface, wcl::kMsgAssocDone, &assoc, sizeof(assoc), true);
    wcl::FirstBeaconEvent beacon = {};
    memcpy(beacon.bssid, j.bssid, 6);
    me->postMessage(me->fIface, wcl::kMsgFirstBeacon, &beacon, sizeof(beacon), true);
    wcl::LinkEvent link = {};
    memcpy(link.bssid, j.bssid, 6);
    link.up = 1;
    link.reason = wcl::kLinkUpReason;
    me->postMessage(me->fIface, wcl::kMsgLinkStatus, &link, sizeof(link), true);
    if (j.encrypted) {
        wcl::SupplicantEvent keys = wcl::keysDone();
        me->postMessage(me->fIface, wcl::kMsgSupplicant, &keys, sizeof(keys), true);
    }
    me->postMessage(me->fIface, wcl::kMsgConnectDone, &done, sizeof(done), true);
    return kIOReturnSuccess;
}

// fJoined goes first: WCL panics on a lost link if getWCL_BSS_INFO still names a network.
IOReturn RtlWifiNative::postLostGated(OSObject *owner, void *, void *, void *, void *) {
    auto *me = static_cast<RtlWifiNative *>(owner);
    if (me->fStopping || !me->fJoined) return kIOReturnAborted;
    me->fJoined = false;
    LOG("the link is down");
    wcl::LinkEvent link = {};
    link.reason = wcl::kLinkLost;
    me->postMessage(me->fIface, wcl::kMsgLinkStatus, &link, sizeof(link), true);
    return kIOReturnSuccess;
}

#undef super

// ---------------------------------------------------------------- interface

#define super IO80211InfraProtocol
OSDefineMetaClassAndStructors(RtlWifiNativeInterface, IO80211InfraProtocol)

bool RtlWifiNativeInterface::setUp(RtlWifiNative *controller) {
    fOwner = controller;                                         // the controller outlives its interface
    if (!init()) return false;
    setInterfaceRole(1);                                         // station
    setInterfaceId(1);
    return true;
}

// ---- data. Packets are copied, so that none of macOS's is held here and stopping has nothing to give back.

static bool mapped(uint64_t address) { return address >> 63; }   // a kernel address

// nullptr: too short, too long or no memory
static mbuf_t copyOut(const IOSkywalkPacket *packet, uint32_t bufferSize) {
    const uint32_t offset = packet->getDataOffset(), length = packet->getDataLength();
    const uint64_t data = packet->getDataVirtualAddress();
    mbuf_t m = nullptr;
    if (length < 14 || length > 1514 || offset > bufferSize - length || !mapped(data)) return nullptr;
    if (mbuf_getpacket(MBUF_DONTWAIT, &m) != 0) return nullptr;  // one cluster, 2048 bytes
    memcpy(mbuf_data(m), reinterpret_cast<const uint8_t *>(data) + offset, length);
    mbuf_setlen(m, length);
    mbuf_pkthdr_setlen(m, length);
    return m;
}

IOSkywalkPacket *RtlWifiNativeInterface::copyIn(mbuf_t frame) {
    const size_t length = mbuf_pkthdr_len(frame);
    IOSkywalkPacket *packet = nullptr;
    if (length < 14 || length > kPacketSize || fRxPool->allocatePacket(&packet, 1) != kIOReturnSuccess) return nullptr;
    // No queue is named: completing a packet to the receive queue panics
    if (packet->prepare(nullptr, 0, 0) == kIOReturnSuccess && mapped(packet->getDataVirtualAddress()) &&
        mbuf_copydata(frame, 0, length, reinterpret_cast<void *>(packet->getDataVirtualAddress())) == 0 &&
        packet->setDataOffsetAndLength(0, static_cast<unsigned>(length)) == kIOReturnSuccess &&
        static_cast<IOSkywalkNetworkPacket *>(packet)->setLinkHeaderLength(14) == kIOReturnSuccess) return packet;
    fRxPool->deallocatePacket(packet);
    return nullptr;
}

// macOS has packets to send. Returns how many were taken; after 0 it waits for requestDequeue().
unsigned RtlWifiNativeInterface::txSubmit(OSObject *owner, IOSkywalkTxSubmissionQueue *, IOSkywalkPacket *const *packets,
                                          unsigned count, void *) {
    auto *me = static_cast<RtlWifiNativeInterface *>(owner);
    IOSkywalkPacket *taken[32];
    unsigned n = 0;
    for (; n < count && n < 32; n++) {
        if (me->fData && me->fData->toAir.room() == 0) break;    // the driver calls wake() when there is room
        mbuf_t m = me->fData ? copyOut(packets[n], kPacketSize) : nullptr;
        if (m && !me->fData->toAir.push(m)) mbuf_freem(m);
        taken[n] = packets[n];
    }
    if (n == 0) return 0;
    if (me->fData) me->fData->air->interruptOccurred(nullptr, nullptr, 0);
    // Frees them. If that fails they stay with macOS and are offered again.
    return reinterpret_cast<IOSkywalkTxCompletionQueue *>(me->fTxComp)->enqueuePackets(taken, n, 0) == kIOReturnSuccess ? n : 0;
}

static unsigned txComplete(OSObject *, IOSkywalkTxCompletionQueue *, IOSkywalkPacket **, unsigned, void *) { return 0; }

// Called after requestEnqueue(), again and again until it returns 0
unsigned RtlWifiNativeInterface::rxFill(OSObject *owner, IOSkywalkRxCompletionQueue *, IOSkywalkPacket **packets,
                                        unsigned count, void *) {
    auto *me = static_cast<RtlWifiNativeInterface *>(owner);
    unsigned n = 0;
    mbuf_t m = nullptr;
    while (n < count && me->fData && me->fData->toHost.pop(m)) {
        if (IOSkywalkPacket *packet = me->copyIn(m)) packets[n++] = packet;
        mbuf_freem(m);
    }
    return n;
}

// Called by RtlWifiDriver with its own gate closed: may only signal
void RtlWifiNativeInterface::wake(void *owner, bool room) {
    auto *me = static_cast<RtlWifiNativeInterface *>(owner);
    if (room) reinterpret_cast<IOSkywalkTxSubmissionQueue *>(me->fTxSub)->requestDequeue(nullptr, 1);
    else      reinterpret_cast<IOSkywalkRxCompletionQueue *>(me->fRxComp)->requestEnqueue(nullptr, 1);
}

// macOS turns the interface on and off here. Nothing else enables the queues.
IOReturn RtlWifiNativeInterface::enable(unsigned options) {
    const IOReturn r = super::enable(options);
    if (r == kIOReturnSuccess)
        fOwner->getWorkQueue()->runAction(&RtlWifiNativeInterface::switchGated, this, this, nullptr, nullptr, nullptr);
    return r;
}

IOReturn RtlWifiNativeInterface::disable(unsigned options) {
    const IOReturn r = super::disable(options);
    fOwner->getWorkQueue()->runAction(&RtlWifiNativeInterface::switchGated, this, nullptr, nullptr, nullptr, nullptr);
    return r;
}

// Sending goes on last and off first: a packet that was taken can always be given back
IOReturn RtlWifiNativeInterface::switchGated(OSObject *owner, void *on, void *, void *, void *) {
    auto *me = static_cast<RtlWifiNativeInterface *>(owner);
    if (me->fQueued != 3) return kIOReturnNotReady;              // before start() or after stop()
    LOG("data %s", on ? "on" : "off");
    if (on) {
        me->fTxComp->enable();
        me->fRxComp->enable();
        me->fTxSub->enable();
        wake(me, false);                                         // for what arrived while it was off
    } else {
        me->fTxSub->disable();
        me->fRxComp->disable();
        me->fTxComp->disable();
    }
    return kIOReturnSuccess;
}

bool RtlWifiNativeInterface::createQueues() {
    const IOSkywalkPacketBufferPool::PoolOptions options = { kPoolPackets, kPoolPackets, kPacketSize, 1, 0, 0, nullptr, 0 };
    fTxPool = reinterpret_cast<IOSkywalkPacketBufferPool *>(IOSkywalkPacketBufferPool::withName("rtlwifi-tx", this, 1, &options));
    fRxPool = reinterpret_cast<IOSkywalkPacketBufferPool *>(IOSkywalkPacketBufferPool::withName("rtlwifi-rx", this, 1, &options));
    if (!fTxPool || !fRxPool) {
        LOG("no packet pool: tx %d, rx %d", fTxPool != nullptr, fRxPool != nullptr);
        return false;
    }
    fTxSub  = IOSkywalkTxSubmissionQueue::withPool(fTxPool, kQueueDepth, 0, this, &txSubmit, nullptr, 0);
    fRxComp = IOSkywalkRxCompletionQueue::withPool(fRxPool, kQueueDepth, 0, this, &rxFill, nullptr, 0);
    fTxComp = IOSkywalkTxCompletionQueue::withPool(fTxPool, kQueueDepth, 0, this, &txComplete, nullptr, 0);
    if (!fTxSub || !fRxComp || !fTxComp) {
        LOG("no packet queue: tx %d, tx done %d, rx %d", fTxSub != nullptr, fTxComp != nullptr, fRxComp != nullptr);
        return false;
    }
    IOEventSource *sources[] = { fTxSub, fTxComp, fRxComp };
    for (IOEventSource *source : sources) {
        if (fOwner->getWorkQueue()->addEventSource(source) != kIOReturnSuccess) return false;
        fQueued++;
    }
    return true;
}

void RtlWifiNativeInterface::releaseQueues() {
    if (fData) fOwner->detachData();                             // the driver does not call wake() after this
    fData = nullptr;
    IOEventSource *sources[] = { fTxSub, fTxComp, fRxComp };
    for (uint32_t i = 0; i < fQueued; i++) {
        sources[i]->disable();
        fOwner->getWorkQueue()->removeEventSource(sources[i]);
    }
    fQueued = 0;
}

// On failure nothing is undone, see RtlWifiNative::start
bool RtlWifiNativeInterface::start(IOService *provider) {
    deferBSDAttach(true);                                        // as Apple's driver does: until the controller is ready
    if (!super::start(provider)) {
        LOG("IO80211InfraInterface::start failed");
        return false;
    }
    fStarted = true;
    uint8_t builtIn = 0;
    setProperty("built-in", &builtIn, sizeof(builtIn));
    ether_addr mac;
    memcpy(mac.octet, fOwner->mac(), 6);
    setHardwareAddress(&mac);

    RegistrationInfo info;
    if (!createQueues() || !initRegistrationInfo(&info, 1, sizeof(info))) {
        LOG("cannot create the packet queues");
        return false;
    }
    info.subFamily = 3;                                          // Wi-Fi
    info.role = 1;
    info.flags = 2;
    info.txPacketTap = info.rxPacketTap = 0x80;
    info.txHeadroom = kHeadroom;
    info.options = 0;
    info.txMaxTransfer -= kHeadroom;
    info.rxMaxTransfer -= kHeadroom;
    memcpy(info.mac, fOwner->mac(), 6);
    IOSkywalkPacketQueue *queues[] = { reinterpret_cast<IOSkywalkPacketQueue *>(fTxSub),
                                       reinterpret_cast<IOSkywalkPacketQueue *>(fTxComp),
                                       reinterpret_cast<IOSkywalkPacketQueue *>(fRxComp) };
    const IOReturn r = registerInfraEthernetInterface(&info, queues, 3, fTxPool, fRxPool);
    if (r != kIOReturnSuccess) {
        LOG("registerInfraEthernetInterface: 0x%x", r);
        return false;
    }
    RtlNativeData *data = nullptr;
    const IOReturn attached = fOwner->attachData(&RtlWifiNativeInterface::wake, this, &data);
    if (attached != kIOReturnSuccess) {
        LOG("RtlWifiDriver does not take data: 0x%x", attached);
        return false;
    }
    fData = data;
    registerService(kIOServiceAsynchronous);
    setRunningState(false);
    return true;
}

// IO80211SkywalkInterface::stop sleeps on the work queue and panics unless the caller holds its gate. IOKit does not
// when the USB adapter is unplugged, so take it here, as Apple's driver does.
void RtlWifiNativeInterface::stop(IOService *provider) {
    fOwner->quiesce();
    fOwner->getWorkQueue()->runAction(&RtlWifiNativeInterface::stopGated, this, provider, nullptr, nullptr, nullptr);
}

IOReturn RtlWifiNativeInterface::stopGated(OSObject *owner, void *provider, void *, void *, void *) {
    static_cast<RtlWifiNativeInterface *>(owner)->finishStop(static_cast<IOService *>(provider));
    return kIOReturnSuccess;
}

void RtlWifiNativeInterface::finishStop(IOService *provider) {
    releaseQueues();
    if (fStarted) {
        // IO80211SkywalkInterface::stop releases its log stream and then still logs to it. IOKit takes the stream's own
        // service apart at the same time, and when that was done first the Mac panicked (2026-12-26). So hold on to it.
        fStopLog = getLogger();
        if (fStopLog) reinterpret_cast<OSObject *>(fStopLog)->retain();
        super::stop(provider);
    }
    fStarted = false;
}

void RtlWifiNativeInterface::free() {
    releaseRef(fTxSub);
    releaseRef(fTxComp);
    releaseRef(fRxComp);
    releaseRef(fTxPool);
    releaseRef(fRxPool);
    CCLogStream *log = fStopLog;
    super::free();
    releaseRef(log);
}

// Everything macOS asks for and does not get is worth knowing: it is the to-do list for joining networks.
IOReturn RtlWifiNativeInterface::unsupported(const char *name) {
    if (OSIncrementAtomic(&fMisses) < 200) LOG("%s is not supported", name);
    return kIOReturnUnsupported;
}

IOReturn RtlWifiNativeInterface::getSUPPORTED_CHANNELS(apple80211_sup_channel_data *data) {
    if (!data) return kIOReturnBadArgument;
    wcl::fillSupportedChannels(data);
    return kIOReturnSuccess;
}

IOReturn RtlWifiNativeInterface::getHW_SUPPORTED_CHANNELS(apple80211_sup_channel_data *data) {
    return getSUPPORTED_CHANNELS(data);
}

IOReturn RtlWifiNativeInterface::getCHANNELS_INFO(apple80211_channels_info *data) {
    if (!data) return kIOReturnBadArgument;
    wcl::fillChannelsInfo(data, fOwner->country());
    return kIOReturnSuccess;
}

// Without an answer macOS says it has joined, but silently saves neither the network nor its password
IOReturn RtlWifiNativeInterface::getCHANNEL(apple80211_channel_data *data) {
    const RtlNativeBss *bss = fOwner->joined();
    if (!data || !bss) return kIOReturnNotReady;
    wcl::fillCurrentChannel(data, bss->channel);
    return kIOReturnSuccess;
}

static const IOReturn kNotAssociated = static_cast<IOReturn>(0xe0822403);   // what Apple's driver answers

IOReturn RtlWifiNativeInterface::getRSSI(apple80211_rssi_data *data) {
    if (!data) return kIOReturnBadArgument;
    if (!fOwner->joined()) return kNotAssociated;
    wcl::fillRssi(data, fOwner->link().rssiDbm);
    return kIOReturnSuccess;
}

// In Mbps
IOReturn RtlWifiNativeInterface::getRATE(apple80211_rate_data *data) {
    if (!data) return kIOReturnBadArgument;
    if (!fOwner->joined()) return kNotAssociated;
    put32(data, 0, 1);
    put32(data, 4, 1);
    put32(data, 8, fOwner->link().mbps);
    return kIOReturnSuccess;
}

IOReturn RtlWifiNativeInterface::getMCS(apple80211_mcs_data *data) {
    if (!data) return kIOReturnBadArgument;
    if (!fOwner->joined()) return kNotAssociated;
    const int32_t mcs = fOwner->link().mcs;
    if (mcs < 0) return kIOReturnUnsupported;
    put32(data, 0, 1);
    put32(data, 4, static_cast<uint32_t>(mcs));
    return kIOReturnSuccess;
}

IOReturn RtlWifiNativeInterface::getOP_MODE(apple80211_opmode_data *data) {
    if (!data) return kIOReturnBadArgument;
    put32(data, 0, 1);
    put32(data, 4, fOwner->joined() ? 1 : 0);                    // 1 = station
    return kIOReturnSuccess;
}

IOReturn RtlWifiNativeInterface::getHW_ADDR(apple80211_hw_mac_address *data) {
    if (!data) return kIOReturnBadArgument;
    put32(data, 0, 1);
    memcpy(reinterpret_cast<uint8_t *>(data) + 4, fOwner->mac(), 6);
    return kIOReturnSuccess;
}

IOReturn RtlWifiNativeInterface::getNSS(apple80211_nss_data *data) {
    if (!data) return kIOReturnBadArgument;
    put32(data, 0, 1);
    put32(data, 4, 1);
    return kIOReturnSuccess;
}

IOReturn RtlWifiNativeInterface::getPOWERSAVE(apple80211_powersave_data *data) {
    if (!data) return kIOReturnBadArgument;
    put32(data, 0, 1);
    put32(data, 4, 0);
    return kIOReturnSuccess;
}

IOReturn RtlWifiNativeInterface::setWCL_SCAN_REQ(apple80211ScanRequest *request) { return fOwner->startScan(request); }

IOReturn RtlWifiNativeInterface::setWCL_SCAN_ABORT(void *) {
    fOwner->abortScan();
    return kIOReturnSuccess;
}

// Called when macOS gives enX another address, for example a private one for a network. The next join uses it.
IOReturn RtlWifiNativeInterface::setMacAddress(ether_addr &mac) {
    if (mac.octet[0] & 1) return kIOReturnBadArgument;
    fOwner->setStationMac(mac.octet);
    return kIOReturnSuccess;
}

IOReturn RtlWifiNativeInterface::setWCL_ASSOCIATE(apple80211AssocCandidates *request) { return fOwner->startJoin(request); }

IOReturn RtlWifiNativeInterface::setWCL_JOIN_ABORT(void *) {
    fOwner->abortJoin();
    return kIOReturnSuccess;
}

IOReturn RtlWifiNativeInterface::setWCL_LEAVE_NETWORK(apple80211_leave_network *) {
    fOwner->leaveNetwork();
    return kIOReturnSuccess;
}

// The network in use, as a scan result. The caller's buffer is 0x840 bytes.
IOReturn RtlWifiNativeInterface::getWCL_BSS_INFO(apple80211_beacon_msg *data) {
    const RtlNativeBss *bss = fOwner->joined();
    if (!data || !bss) return kIOReturnNotReady;
    return wcl::encodeScanResult(*bss, *reinterpret_cast<uint8_t (*)[wcl::kMaxScanResult]>(data)) ? kIOReturnSuccess : kIOReturnError;
}

IOReturn RtlWifiNativeInterface::getWCL_EXTENDED_BSS_INFO(apple80211_extended_bss_info *data) {
    const RtlNativeBss *bss = fOwner->joined();
    if (!data || !bss) return kIOReturnNotReady;
    wcl::fillExtendedInfo(data, *bss);
    return kIOReturnSuccess;
}

IOReturn RtlWifiNativeInterface::getWCL_LOW_LATENCY_INFO(apple80211_low_latency_info *data) {
    if (!data) return kIOReturnBadArgument;
    put32(data, 0, 0);                                           // 4 bytes: no AWDL peer, no real-time traffic
    return kIOReturnSuccess;
}

// address (6 bytes), up, set the link, set the access point, padding, reason
IOReturn RtlWifiNativeInterface::setWCL_LINK_STATE_UPDATE(apple80211_wcl_update_link_state *data) {
    if (!data) return kIOReturnBadArgument;
    uint8_t *p = reinterpret_cast<uint8_t *>(data);
    LOG("link state: up %u, link %u, access point %u, reason %u", p[6], p[7], p[8], get32(p, 0xc));
    if (!p[6]) {
        setCurrentApAddress(nullptr);
        setLinkState(static_cast<IO80211LinkState>(1), get32(p, 0xc), false, 0);
        return kIOReturnSuccess;
    }
    if (p[8]) setCurrentApAddress(reinterpret_cast<ether_addr *>(p));
    if (p[7]) setLinkState(static_cast<IO80211LinkState>(2), 0, false, 0);
    return kIOReturnSuccess;
}
