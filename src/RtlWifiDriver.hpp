#ifndef RtlWifiDriver_hpp
#define RtlWifiDriver_hpp
#include <IOKit/IOService.h>
#include <IOKit/network/IOEthernetController.h>
#include <IOKit/network/IOEthernetInterface.h>
#include <IOKit/network/IOGatedOutputQueue.h>
#include <IOKit/network/IONetworkMedium.h>
#include <IOKit/usb/IOUSBHostInterface.h>
#include <IOKit/usb/IOUSBHostPipe.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/network/IONetworkStats.h>
#include "RtlWifiShared.h"
#include "RtlWifiDataPlane.hpp"
#include "RtlWifiStability.hpp"
#include "RtlWifiTxQueue.hpp"
#include "RtlWifiLink.hpp"
#include "RtlWifiAsyncRing.hpp"
#include "RtlWifiNativeBridge.h"
#include "RtlWifiNativeData.hpp"

struct RtlReg32Val;
struct RtlRfRegVal;

class IOBufferMemoryDescriptor;

class RtlWifiDriver : public IOEthernetController {
    OSDeclareDefaultStructors(RtlWifiDriver)
    IOUSBHostInterface *fInterface;
    IOUSBHostPipe *fPipeIn;     // bulk IN  0x81
    IOUSBHostPipe *fPipeOut2;   // bulk OUT 0x02
    IOUSBHostPipe *fPipeOut3;   // bulk OUT 0x03

    // Raw vendor-request register access (request 0x05, 0xC0 read / 0x40 write)
    IOReturn readReg(uint16_t reg, void *buf, uint16_t len);
    IOReturn writeReg(uint16_t reg, const void *buf, uint16_t len);
    uint8_t  rd8(uint16_t reg);
    uint16_t rd16(uint16_t reg);
    uint32_t rd32(uint16_t reg);
    void     wr8(uint16_t reg, uint8_t v);
    void     wr16(uint16_t reg, uint16_t v);
    void     wr32(uint16_t reg, uint32_t v);

    // Bring-up steps (sequence taken from Linux rtl8xxxu, RTL8188FU path)
    IOReturn powerOn();
    void     reset8051();
    IOReturn writeN(uint16_t addr, const uint8_t *buf, uint32_t len);
    IOReturn downloadFirmware();
    IOReturn startFirmware();

    // Queue/MAC init (rtl8xxxu_init_queue_reserved_page / _priority / _init_mac)
    uint8_t  fEpTxHigh, fEpTxNormal, fEpTxLow, fEpTxCount;
    void     configEndpoints(uint8_t nrOutEps);
    void     initQueueReservedPage();
    IOReturn initQueuePriority();
    IOReturn initMac();
    IOReturn initAntenna();
    uint32_t fRegErrors;         // failed register accesses

    // PHY / RF init and deferred MAC steps (rtl8188fu_init_phy_bb / _init_phy_rf / init_device tail)
    uint8_t  fChipCut;
    IOReturn writeRfReg(uint8_t reg, uint32_t data);
    uint32_t initPhyRegs(const struct RtlReg32Val *tbl, unsigned int len);
    IOReturn initPhyBb();
    IOReturn initPhyRf();
    IOReturn postRfInit();
    IOReturn initMacTail();
    uint32_t readRfReg(uint8_t reg);
    IOReturn initCalib();
    bool     calibrateIq();
    void     setTxPower(uint8_t channel);
    void     spurCalibration(uint8_t channel);
    IOReturn setChannel20(uint8_t channel);
    void     initStatistics();
    void     rxProbe(uint8_t channel, char tag);
    IOReturn txMgmt(const uint8_t *frame, uint16_t len, uint8_t rate, uint8_t channel, char tag);
    IOReturn txProbeRequest(uint8_t channel, uint8_t rate, char tag, bool directed = false);
    IOReturn txAuth(uint8_t channel, uint8_t rate, char tag);
    IOReturn txAssoc(uint8_t channel, uint8_t rate, char tag);
    IOReturn txData(const uint8_t *frame, uint16_t len, uint8_t rate, uint8_t channel, char tag);
    IOReturn txDataSec(const uint8_t *frame, uint16_t len, uint8_t rate, uint8_t channel, char tag, uint32_t secType, bool bmc, int32_t swSeq = -1);
    void     runDhcpTest(uint8_t channel);
    uint16_t fRxWaitMs;          // how long rxProbe() listens
    uint8_t  fMsg1Repeats;       // times the AP repeated message 1 after our answer: it did not accept our key
    void     sendDeauth();
    bool     fStopOnOffer, fHaveOffer, fOfferProt, fOfferBcast;
    uint8_t  fOfferIp[4], fOfferSrv[4];
    uint32_t fMsg3Retx;
    uint64_t fTxPn;
    // Network interface (IOEthernetController side)
    bool     startHardware(IOService *provider);
    bool     createMediumTables();
    IOEthernetInterface *fNetif;
    bool     fNetifEnabled, fKeysUp;
    uint32_t fNetTxDropped;
    // Data path (v25): asynchronous receive on bulk-IN, transmit from outputPacket()
    IOBufferMemoryDescriptor *fRxMd[rtl8188f::kRxRingSize];
    RtlTxBeRing fTxBeRing;
    RtlTxHiRing fTxHiRing;
    rtl8188f::TxQueue<mbuf_t, rtl8188f::kTxUrgentQueue, rtl8188f::kTxAckQueue, rtl8188f::kTxBulkQueue> fTxQueue;
    bool     fTxPumping;
    uint32_t fTxUrgentCount, fTxAckCount, fTxAcksReplaced, fTxUrgentDrops;
    void     pumpTx();
    void     sendPacket(mbuf_t packet);
    void     flushTx();
    void     applyResponseRates();
    // Aggregated upload: the driver numbers all QoS data frames (TID 0) itself
    uint16_t fTxSeq;
    rtl8188f::TxBaSession fTxBa;
    rtl8188f::AmpduLimits fAmpdu;
    IOTimerEventSource *fTxBaTimer;
    uint32_t fTxBaStarted, fTxBaFailed, fTxAmpduFrames;
    void     applyAmpduLimits();
    bool     mayTransmit();
    void     stopTxBa(bool tellAp, uint16_t reason);
    void     onTxBaTimer(IOTimerEventSource *sender);
    // Signal strength and frequency offset of the AP, handled in the watchdog
    rtl8188f::SignalAverage fSignal;
    rtl8188f::LinkRate fTxRate, fRxRate;         // as reported by the firmware; of the last data frame from the AP
    rtl8188f::LinkRate linkRate() const { return fTxRate.mbps() ? fTxRate : fRxRate; }   // until the first report
    rtl8188f::CfoTracker    fCfo;
    rtl8188f::SignalLevel   fSignalLevel;
    void     sendRateMask();
    uint8_t  fCrystalCap;
    bool     fAtcOn;
    void     writeCrystalCap(uint8_t cap);
    void     writeAtc(bool on);
    void     trackLink();
    rtl8188f::RtlDigController fDig;
    rtl8188f::RtlLinkWatchdog fWatchdog;
    rtl8188f::RtlThermalTracker fThermal;
    rtl8188f::RtlPmkCache fPmkCache;
    // Block Ack receive sessions, one per TID. An item is one MPDU: a chain of packets, or null if
    // the MPDU carried nothing for the network stack (its sequence number must still be consumed).
    static constexpr uint8_t kBaTids = 8;
    struct RxBaSession {
        bool     active;
        uint8_t  token;
        uint16_t startSeq;
        uint16_t markedHead;     // head position when the gap timer was armed, 0xFFFF = nothing held
    };
    rtl8188f::RtlRxReorderWindow<mbuf_t> fRxReorder[kBaTids];
    RxBaSession fBa[kBaTids];
    rtl8188f::RxDupFilter fRxDup;
    IOTimerEventSource *fReorderTimer;
    bool     fReorderTimerArmed, fBaStatsDirty;
    uint32_t fRxQueued;          // packets queued to the stack since the last flushInputQueue()
    uint32_t fBaRequests, fBaAccepted, fBaDeclined, fBaEnded;
    uint32_t fRxBaMpdus, fRxHeld, fRxGapTimeouts, fRxDuplicates;
    void     handleBaAction(const uint8_t *f, uint32_t n);
    IOReturn txMgmtAsync(const uint8_t *frame, uint16_t len, uint8_t rate);
    void     deliverRx(mbuf_t chain);
    void     dropRx(mbuf_t chain);
    void     acceptMpdu(const uint8_t *f, bool isQos, mbuf_t chain);
    void     armReorderTimer();
    void     onReorderTimer(IOTimerEventSource *sender);
    void     endBaSessions();
    void     publishBaStats();
    IONetworkStats *fNetStats;
    bool     fIsEncrypted;
    int8_t   fApSecOffset;
    uint32_t fAmsduSubframes;
    uint32_t fRoamCount;
    uint8_t  fPendingGtk[320];
    uint16_t fPendingGtkLen;
    volatile bool fHavePendingGtk;
    IOReturn setChannelBw(uint8_t primaryCh, int8_t secOffset);
    void     setBssidFilter(bool enable);
    void     handleGtkRekey(const uint8_t *eapol, size_t len);
    IOTimerEventSource *fWatchdogTimer;
    uint8_t  fH2cBox;
    bool     fHt40Active;
    bool     fBeaconSeen;
    uint32_t fUsbErrWindow;
    uint32_t fGtkRekeyCount;
    uint32_t fUsbStallRecoveries;
    uint32_t fDriverState;
    int32_t  fLastRssiDbm;
    uint32_t fTxRateReports;
    char     fTargetSsid[RTL_WIFI_MAX_SSID_LEN + 1];
    uint8_t  fTargetSsidLen;
    RtlWifiScanList fScanList;
    RtlNativeBssList *fNativeScan = nullptr;     // set while a scan runs for the native Wi-Fi kext
    uint32_t          fScanMask = RTL_NATIVE_ALL_CHANNELS;
    bool              fNativeEnabled = false;
    uint8_t  fTargetBssid[6];                    // macOS chooses the access point itself: join only this one
    uint8_t  fTargetChannel = 0;                 // its channel, 0 = any access point with the right name
    // Joined for the native Wi-Fi kext: the data belongs to enX then, and en0 stays down
    bool     forNative() const { return fTargetChannel != 0; }
    RtlNativeData fNative;
    UInt32   queuePacket(mbuf_t packet);
    void     flushRx();
    void     drainAir();
    void     onAir(IOInterruptEventSource *, int) { drainAir(); }
    void     sendH2c(const rtl8188f::H2cCommand &cmd);
    void     txBeComplete(unsigned idx, IOReturn status);
    void     txHiComplete(unsigned idx, IOReturn status);
    static void txBeCompleteStatic(void *owner, void *param, IOReturn status, uint32_t bytes);
    static void txHiCompleteStatic(void *owner, void *param, IOReturn status, uint32_t bytes);
    void     onWatchdogTick(IOTimerEventSource *sender);
    bool     connectToCurrentTarget();
    volatile int32_t fRxInflight;
    volatile bool    fRxRunning;
    uint32_t fRxErrRun;
    uint8_t  *fTxFrame;
    uint8_t  fGtkCipher;
    uint32_t fNetTxPackets, fNetTxErrors, fNetRxPackets, fNetRxDropped;
    // USB error recovery: completions only set flags, the watchdog does the blocking work
    volatile bool fRxNeedsReset, fRxRefill, fTxNeedsReset, fTxHiNeedsReset;
    bool     fRxIdle[rtl8188f::kRxRingSize];
    uint32_t fRxRecoverRun, fTxRecoverRun;   // recoveries since the last successful transfer
    void     kickWatchdog(uint32_t recoverRun);
    void     recoverUsb();
    void     startRx();
    void     stopRx();
    void     waitForRx();
    void     tellApAsleep(bool asleep);
    void     submitRx(unsigned idx);
    void     rxComplete(unsigned idx, IOReturn status, uint32_t bytes);
    void     handleRx(const uint8_t *buf, uint32_t len);
    bool     rxFrame(const uint8_t *f, uint32_t len, uint32_t desc0);
    static void rxCompleteStatic(void *owner, void *param, IOReturn status, uint32_t bytes);
    IOReturn txEapolMsg2(uint8_t channel, char tag);
    void     runHandshake(uint8_t channel);
    IOReturn txEapolMsg4(uint8_t channel, char tag);
    void     camWrite(uint8_t idx, uint8_t cipher, uint8_t keyId, bool group, const uint8_t *mac, const uint8_t *key16);
    void     installKeys(uint8_t gtkCipher, uint8_t gtkId, const uint8_t *gtk16, uint8_t channel);
    uint8_t  fMsg3[400];
    uint16_t fMsg3Len;
    bool     fHaveMsg3;
    void     selfTest();
    uint8_t  fPmk[32];
    uint8_t  fPtk[48];
    uint8_t  fAnonce[32];
    uint8_t  fSnonce[32];
    uint8_t  fReplay[8];
    uint8_t  fOwnRsn[22];
    bool     fHavePmk, fHavePtk, fHaveMsg1, fStopOnMsg1, fStopOnMsg3, fNewMsg1;
    uint8_t  fApBssid[6];
    bool     fHaveAp, fApHasWmm, fStopOnAp, fStopOnAuth, fStopOnAssoc, fAuthOk, fAssocOk;
    rtl8188f::RtlReconnectBackoff fReconnect;
    bool     fWantLink;          // a link was established and the user has not ended it: keep reconnecting
    uint32_t fUserEpoch;         // bumped by every user connect/disconnect request
    void     enterRecovery();
    bool     reinitHardware();
    void     configureQueues();
    uint8_t  fApIes[640];
    uint16_t fApIeLen;
    uint16_t fApCap;
    uint8_t  fApChannel;
    void     setStationMode();
    void     setCrystalCap(uint8_t cap);
    void     scanAll();

    // USB calls that wait open the work loop's gate, so stop() can run while a scan, a connection attempt or the
    // watchdog is in the middle of one. Each of these holds a Busy; stop() waits for them before it frees anything.
    volatile bool    fStopping = false;
    volatile int32_t fBusy = 0;                  // changed with the gate closed only
    struct Busy {
        explicit Busy(RtlWifiDriver *d) : fD(d) { fD->fBusy = fD->fBusy + 1; }
        ~Busy() { fD->fBusy = fD->fBusy - 1; }
        Busy(const Busy &) = delete;
        Busy &operator=(const Busy &) = delete;
        RtlWifiDriver *fD;
    };
    void     waitForUsers();
    void     closeUsb();

    // eFuse (rtl8xxxu_read_efuse8 / rtl8xxxu_read_efuse)
    IOReturn readEfuse8(uint16_t offset, uint8_t *data);
    IOReturn readEfuse();
    uint8_t  fEfuse[512];
    uint8_t  fMac[6];            // the adapter's own address (eFuse 0xd7), or that of RtlWifiNative's interface
    void     setStationMac(const uint8_t *mac);

public:
    bool start(IOService *provider) override;
    void stop(IOService *provider) override;
    void free() override;
    bool willTerminate(IOService *provider, IOOptionBits options) override;
    bool didTerminate(IOService *provider, IOOptionBits options, bool *defer) override;

    // IOEthernetController overrides
    IOOutputQueue *createOutputQueue() override;
    IOReturn getHardwareAddress(IOEthernetAddress *addr) override;
    IOReturn getPacketFilters(const OSSymbol *group, UInt32 *filters) const override;
    IOReturn enable(IONetworkInterface *netif) override;
    IOReturn disable(IONetworkInterface *netif) override;
    IOReturn selectMedium(const IONetworkMedium *medium) override;
    IOReturn setMulticastMode(bool active) override;
    IOReturn setMulticastList(IOEthernetAddress *addrs, UInt32 count) override;
    IOReturn setPromiscuousMode(bool active) override;
    UInt32   outputPacket(mbuf_t packet, void *param) override;

    // IOUserClient runtime control API (used by RtlWifiMenuBar.app & rtl8188ctl)
    IOReturn ucGetStatus(RtlWifiStatus *out);
    IOReturn ucStartScan();
    IOReturn ucEnableNative();
    IOReturn nativeScan(RtlNativeBssList *out, uint32_t channelMask);
    IOReturn nativeMac(uint8_t *mac);
    IOReturn nativeJoin(RtlNativeJoin *join);
    IOReturn nativeAttach(RtlNativeData::Wake wake, void *host, RtlNativeData **data);
    IOReturn nativeDetach();
    bool     nativeLinked(RtlNativeLink *link) const {
        const rtl8188f::LinkRate rate = linkRate();
        if (link) *link = {fLastRssiDbm, rate.mbps(), rate.mcs()};
        return fKeysUp && forNative();
    }
    IOReturn ucGetScanResults(RtlWifiScanList *out);
    IOReturn ucConnect(const RtlWifiConnectReq *req);
    IOReturn ucDisconnect();
    IOReturn ucGetDiagnostics(RtlWifiDiagnostics *out);
    IOReturn setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice) override;
};

// Published only on request (rtl8188ctl native): the provider of the experimental RtlWifiNative.kext
class RtlWifiNativeNub : public IOService {
    OSDeclareDefaultStructors(RtlWifiNativeNub)
public:
    using IOService::callPlatformFunction;
    IOReturn callPlatformFunction(const OSSymbol *name, bool wait, void *p1, void *p2, void *p3, void *p4) override;
    IOWorkLoop *getWorkLoop() const override { return fWorkLoop ? fWorkLoop : IOService::getWorkLoop(); }
    void free() override;
private:
    IOWorkLoop *fWorkLoop;       // the native kext's own, see RTL_NATIVE_FN_WORKLOOP
};
#endif
