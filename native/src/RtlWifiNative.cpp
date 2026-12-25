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
    fScan = static_cast<RtlNativeBssList *>(IOMallocZero(sizeof(RtlNativeBssList)));
    fScanCall = thread_call_allocate(&RtlWifiNative::scanThread, this);
    if (!fScan || !fScanCall || !createWorkQueue() || !createLogging()) {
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

void RtlWifiNative::stop(IOService *provider) {
    quiesce();
    if (fScanCall && thread_call_cancel_wait(fScanCall)) release();   // it will not run: drop its reference
    super::stop(provider);
    shareWorkQueue(false);
}

void RtlWifiNative::free() {
    if (fScanCall) {
        thread_call_cancel_wait(fScanCall);
        thread_call_free(fScanCall);
        fScanCall = nullptr;
    }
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
    return versionString(data, "RtlWifiNative 0.1");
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
        result = fNub->callPlatformFunction(RTL_NATIVE_FN_SCAN, true, fScan,
                                            reinterpret_cast<void *>(static_cast<uintptr_t>(1u << ch)), nullptr, nullptr);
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

// Nothing is sent while the link is down. Taking no packet leaves them in the ring.
static unsigned txSubmit(OSObject *, IOSkywalkTxSubmissionQueue *, IOSkywalkPacket *const *, unsigned, void *) { return 0; }
static unsigned txComplete(OSObject *, IOSkywalkTxCompletionQueue *, IOSkywalkPacket **, unsigned, void *) { return 0; }
static unsigned rxComplete(OSObject *, IOSkywalkRxCompletionQueue *, IOSkywalkPacket **, unsigned, void *) { return 0; }

bool RtlWifiNativeInterface::createQueues() {
    const IOSkywalkPacketBufferPool::PoolOptions options = { kPoolPackets, kPoolPackets, kPacketSize, 1, 0, 0, nullptr, 0 };
    fTxPool = reinterpret_cast<IOSkywalkPacketBufferPool *>(IOSkywalkPacketBufferPool::withName("rtlwifi-tx", this, 1, &options));
    fRxPool = reinterpret_cast<IOSkywalkPacketBufferPool *>(IOSkywalkPacketBufferPool::withName("rtlwifi-rx", this, 1, &options));
    if (!fTxPool || !fRxPool) {
        LOG("no packet pool: tx %d, rx %d", fTxPool != nullptr, fRxPool != nullptr);
        return false;
    }
    fTxSub  = IOSkywalkTxSubmissionQueue::withPool(fTxPool, kQueueDepth, 0, this, &txSubmit, nullptr, 0);
    fRxComp = IOSkywalkRxCompletionQueue::withPool(fRxPool, kQueueDepth, 0, this, &rxComplete, nullptr, 0);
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
    if (fStarted) super::stop(provider);
    fStarted = false;
}

void RtlWifiNativeInterface::free() {
    releaseRef(fTxSub);
    releaseRef(fTxComp);
    releaseRef(fRxComp);
    releaseRef(fTxPool);
    releaseRef(fRxPool);
    super::free();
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

IOReturn RtlWifiNativeInterface::getOP_MODE(apple80211_opmode_data *data) {
    if (!data) return kIOReturnBadArgument;
    put32(data, 0, 1);
    put32(data, 4, 0);                                           // not associated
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
