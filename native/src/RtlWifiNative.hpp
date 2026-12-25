// Experimental: presents the RTL8188FU to macOS as a native Wi-Fi card. Scanning only, no joining and no data yet.
#pragma once
#include "AppleWifi15.hpp"
#include "WclFormat.hpp"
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
    void     quiesce();                 // no scan is started or reported from here on
    bool     poweredOn() const { return fPowerOn; }
    const uint8_t *mac() const { return fMac; }
    const char    *country() const { return fCountry; }

private:
    bool createLogging();
    bool shareWorkQueue(bool share);
    bool createWifiInterface();
    bool joinPowerTree();
    void scanWork();
    static void scanThread(thread_call_param_t owner, thread_call_param_t);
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
    bool                    fPowerOn;
    uint8_t                 fMac[6];
    char                    fCountry[3];
};

class RtlWifiNativeInterface : public IO80211InfraProtocol {
    OSDeclareDefaultStructors(RtlWifiNativeInterface)
public:
    bool setUp(RtlWifiNative *controller);
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;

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

    IOReturn setMacAddress(ether_addr &) override { return kIOReturnSuccess; }   // the chip keeps its own address
    IOReturn getSUPPORTED_CHANNELS(apple80211_sup_channel_data *) override;
    IOReturn getHW_SUPPORTED_CHANNELS(apple80211_sup_channel_data *) override;
    IOReturn getCHANNELS_INFO(apple80211_channels_info *) override;
    IOReturn getOP_MODE(apple80211_opmode_data *) override;
    IOReturn getHW_ADDR(apple80211_hw_mac_address *) override;
    IOReturn getNSS(apple80211_nss_data *) override;
    IOReturn getPOWERSAVE(apple80211_powersave_data *) override;
    IOReturn setPOWERSAVE(apple80211_powersave_data *) override { return kIOReturnSuccess; }
    IOReturn setWCL_SCAN_REQ(apple80211ScanRequest *) override;
    IOReturn setWCL_SCAN_ABORT(void *) override;
#include "InfraProtocolStubs.inc"

private:
    enum { kHeadroom = 0x40, kQueueDepth = 128, kPoolPackets = 512, kPacketSize = 2048 };
    IOReturn unsupported(const char *name);
    static IOReturn stopGated(OSObject *me, void *provider, void *, void *, void *);
    bool     createQueues();
    void     finishStop(IOService *provider);
    void     releaseQueues();

    RtlWifiNative             *fOwner;
    IOSkywalkPacketBufferPool *fTxPool, *fRxPool;
    IOEventSource             *fTxSub, *fTxComp, *fRxComp;
    uint32_t                   fQueued;            // sources added to the work queue
    volatile UInt32            fMisses;
    bool                       fStarted;           // the superclass has something to stop
};
