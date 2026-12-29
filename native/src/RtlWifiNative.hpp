// Experimental: presents the RTL8188FU to macOS as a native Wi-Fi card. Scans, joins and moves data.
#pragma once
#include "AppleWifi15.hpp"
#include "WclFormat.hpp"
#include "../../src/RtlWifiNativeData.hpp"
#include <kern/thread_call.h>

class RtlWifiNativeInterface;

class RtlWifiNative : public IO80211Controller {
    OSDeclareDefaultStructors(RtlWifiNative)
public:
    using IO80211Controller::attachInterface;
    using IO80211Controller::detachInterface;
    using IO80211Controller::getHardwareAddress;

    IOService *probe(IOService *provider, SInt32 *score) override;
    bool start(IOService *provider) override;
    bool willTerminate(IOService *provider, IOOptionBits options) override;
    void stop(IOService *provider) override;
    void free() override;
    void joinPMtree(IOService *child) override;
    IOReturn setPowerState(unsigned long state, IOService *) override;

    bool createWorkQueue() override;
    IO80211WorkQueue *getWorkQueue() const override { return fWorkQueue; }
    CCLogStream *getLogger() const override { return fLogStream; }
    void *getFaultReporterFromDriver() override { return fFaultReporter; }

    IOReturn getHardwareAddress(IOEthernetAddress *address) override;
    IOReturn setMulticastMode(bool) override { return kIOReturnSuccess; }
    IOReturn setPromiscuousMode(bool) override { return kIOReturnSuccess; }
    IOReturn setMulticastList(ether_addr const *, unsigned int) override { return kIOReturnSuccess; }
    IOReturn enable(IONetworkInterface *) override { return kIOReturnSuccess; }
    IOReturn disable(IONetworkInterface *) override { return kIOReturnSuccess; }

    bool isCommandProhibited(int) override { return false; }
    IOReturn handleCardSpecific(IO80211SkywalkInterface *, unsigned long, void *, bool) override { return kIOReturnUnsupported; }
    IOReturn getDRIVER_VERSION(IO80211SkywalkInterface *, apple80211_version_data *) override;
    IOReturn getHARDWARE_VERSION(IO80211SkywalkInterface *, apple80211_version_data *) override;
    IOReturn getCARD_CAPABILITIES(IO80211SkywalkInterface *, apple80211_capability_data *) override;
    IOReturn getPOWER(IO80211SkywalkInterface *, apple80211_power_data *) override;
    IOReturn setPOWER(IO80211SkywalkInterface *, apple80211_power_data *) override;
    IOReturn getCOUNTRY_CODE(IO80211SkywalkInterface *, apple80211_country_code_data *) override;
    IOReturn setCOUNTRY_CODE(IO80211SkywalkInterface *, apple80211_country_code_data *) override;
    IOReturn setGET_DEBUG_INFO(IO80211SkywalkInterface *, apple80211_debug_command *) override { return kIOReturnUnsupported; }

    IOReturn startScan(const void *request);
    void     abortScan();
    IOReturn startJoin(const void *request);
    void     abortJoin();
    void     leaveNetwork();
    const RtlNativeLink &link() const { return fLink; }
    const RtlNativeBss *joined() const { return fJoined ? &fBss : nullptr; }
    void     quiesce();                 // no scan is started or reported from here on
    bool     poweredOn() const { return fPowerOn; }
    const uint8_t *mac() const { return fMac; }
    IOReturn attachData(RtlNativeData::Wake wake, void *host, RtlNativeData **data) {
        return fNub->callPlatformFunction(RTL_NATIVE_FN_ATTACH, true, reinterpret_cast<void *>(wake), host, data, nullptr);
    }
    void     detachData() { driver(RTL_NATIVE_FN_DETACH); }
    void     setStationMac(const uint8_t *mac) { memcpy(fStationMac, mac, 6); }
    const char    *country() const { return fCountry; }

private:
    bool createLogging();
    bool shareWorkQueue(bool share);
    bool createWifiInterface();
    bool joinPowerTree();
    void scanWork();
    static void scanThread(thread_call_param_t owner, thread_call_param_t);
    void linkWork();
    void wakeLinkWork(uint32_t seconds);
    void drain(thread_call_t call);
    IOReturn driver(const char *function, void *p1 = nullptr) {
        return fNub->callPlatformFunction(function, true, p1, nullptr, nullptr, nullptr);
    }
    static void linkThread(thread_call_param_t owner, thread_call_param_t);
    static IOReturn takeLinkGated(OSObject *owner, void *ops, void *turn, void *, void *);
    static IOReturn postJoinGated(OSObject *owner, void *turn, void *, void *, void *);
    static IOReturn postLostGated(OSObject *owner, void *, void *, void *, void *);
    static IOReturn postScanGated(OSObject *owner, void *result, void *, void *, void *);
    static IOReturn postPowerGated(OSObject *owner, void *, void *, void *, void *);

    IOService              *fNub;
    IO80211WorkQueue       *fWorkQueue;
    OSObject               *fLogPipe, *fSnapshotPipe, *fFaultReporter;
    CCLogStream            *fLogStream;
    CCDataStream           *fFaultStream;
    RtlWifiNativeInterface *fIface;
    RtlNativeBssList       *fScan;
    thread_call_t           fScanCall;
    volatile UInt32         fScanBusy;
    volatile bool           fScanAborted, fStopping, fAsleep;
    uint32_t                fScanMask;

    enum : uint32_t { kLeave = 1, kJoin = 2 };
    IOLock                 *fRadio;     // held by the thread that is using RtlWifiDriver, never while waiting for a scan slot
    thread_call_t           fLinkCall;
    RtlNativeJoin          *fWork;      // the attempt in progress, used under fRadio
    // Used on the work queue only
    RtlNativeJoin           fRequest;
    RtlNativeBss            fBss;
    uint32_t                fLinkOps, fTurn;       // fTurn changes when the attempt in progress no longer matters
    volatile bool           fJoined;
    RtlNativeLink           fLink;                 // read every second by linkWork(); each number is valid by itself
    bool                    fPowerOn;
    uint8_t                 fMac[6], fStationMac[6];   // the card's own, and the one macOS wants used on the next network
    char                    fCountry[3];
};

class RtlWifiNativeInterface : public IO80211InfraProtocol {
    OSDeclareDefaultStructors(RtlWifiNativeInterface)
public:
    bool setUp(RtlWifiNative *controller);
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    IOReturn enable(unsigned options) override;
    IOReturn disable(unsigned options) override;

    IO80211Controller *getController() override { return fOwner; }
    void *getTxCompQueue() override { return fTxComp; }
    void *getRxCompQueue() override { return fRxComp; }
    void *getTxSubQueue(apple80211_wme_ac) override { return fTxSub; }
    void *getTxPacketPool() override { return fTxPool; }
    void *getRxPacketPool() override { return fRxPool; }
    UInt32 getNumTxQueues() override { return 1; }
    UInt32 getTxHeadroom() override { return kHeadroom; }
    UInt32 pendingPackets(unsigned char) override { return 0; }
    UInt32 packetSpace(unsigned char) override { return kQueueDepth; }

    IOReturn setMacAddress(ether_addr &) override;
    IOReturn getSUPPORTED_CHANNELS(apple80211_sup_channel_data *) override;
    IOReturn getHW_SUPPORTED_CHANNELS(apple80211_sup_channel_data *) override;
    IOReturn getCHANNELS_INFO(apple80211_channels_info *) override;
    IOReturn getCHANNEL(apple80211_channel_data *) override;
    IOReturn getRSSI(apple80211_rssi_data *) override;
    IOReturn getRATE(apple80211_rate_data *) override;
    IOReturn getMCS(apple80211_mcs_data *) override;
    IOReturn getOP_MODE(apple80211_opmode_data *) override;
    IOReturn getHW_ADDR(apple80211_hw_mac_address *) override;
    IOReturn getNSS(apple80211_nss_data *) override;
    IOReturn getPOWERSAVE(apple80211_powersave_data *) override;
    IOReturn setPOWERSAVE(apple80211_powersave_data *) override { return kIOReturnSuccess; }
    IOReturn setWCL_SCAN_REQ(apple80211ScanRequest *) override;
    IOReturn setWCL_SCAN_ABORT(void *) override;
    IOReturn setWCL_ASSOCIATE(apple80211AssocCandidates *) override;
    IOReturn setWCL_JOIN_ABORT(void *) override;
    IOReturn setWCL_LEAVE_NETWORK(apple80211_leave_network *) override;
    IOReturn setWCL_LINK_STATE_UPDATE(apple80211_wcl_update_link_state *) override;
    IOReturn setWCL_LINK_UP_DONE(void *) override { return kIOReturnSuccess; }
    IOReturn getWCL_BSS_INFO(apple80211_beacon_msg *) override;
    IOReturn getWCL_EXTENDED_BSS_INFO(apple80211_extended_bss_info *) override;
    // A join fails unless these three succeed. The chip has nothing to report or set for them.
    IOReturn getWCL_LOW_LATENCY_INFO(apple80211_low_latency_info *) override;
    IOReturn setWCL_UPDATE_FAST_LANE(apple80211_fastlane *) override { return kIOReturnSuccess; }
    IOReturn setWCL_WNM_OPS(apple80211_wcl_wnm_config_t *) override { return kIOReturnSuccess; }
#include "InfraProtocolStubs.inc"

private:
    enum { kHeadroom = 0x40, kQueueDepth = 128, kPoolPackets = 512, kPacketSize = 2048 };
    IOReturn unsupported(const char *name);
    static IOReturn stopGated(OSObject *me, void *provider, void *, void *, void *);
    static IOReturn switchGated(OSObject *me, void *on, void *, void *, void *);
    static void     wake(void *me, bool room);
    static unsigned txSubmit(OSObject *me, IOSkywalkTxSubmissionQueue *, IOSkywalkPacket *const *packets, unsigned count, void *);
    static unsigned rxFill(OSObject *me, IOSkywalkRxCompletionQueue *, IOSkywalkPacket **packets, unsigned count, void *);
    IOSkywalkPacket *copyIn(mbuf_t frame);
    bool     createQueues();
    void     finishStop(IOService *provider);
    void     releaseQueues();

    RtlWifiNative             *fOwner;
    RtlNativeData             *fData;              // used on the work queue; null when not attached
    IOSkywalkPacketBufferPool *fTxPool, *fRxPool;
    IOEventSource             *fTxSub, *fTxComp, *fRxComp;
    uint32_t                   fQueued;            // sources added to the work queue
    volatile UInt32            fMisses;
    bool                       fStarted;           // the superclass has something to stop
    CCLogStream               *fStopLog;           // kept from stop() to free(), see finishStop()
};
