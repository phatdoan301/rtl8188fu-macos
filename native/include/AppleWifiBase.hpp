// Hand-written part of the private Wi-Fi declarations: nested types, factories and option blocks.
#pragma once
#include <IOKit/IOEventSource.h>
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOReportTypes.h>
#include <IOKit/network/IOEthernetController.h>
#include <stdarg.h>

class CCPipe;
class CCStream;
class CCLogStream;
class CCDataStream;
class CCFaultReporter;
class IO80211SkywalkInterface;
class IOSkywalkPacket;
class IOSkywalkPacketQueue;
class IOSkywalkPacketBufferPool;
class IOSkywalkTxSubmissionQueue;
class IOSkywalkTxCompletionQueue;
class IOSkywalkRxCompletionQueue;

struct ether_addr { uint8_t octet[6]; };
struct apple80211_channel { uint32_t version, channel, flags; };

// com.apple.driver.corecapture
struct CCPipeOptions {
    uint64_t type;                // 0x000
    uint64_t dataType;            // 0x008
    uint64_t size;                // 0x010
    uint64_t notifySize;          // 0x018
    uint32_t notifyThreshold;     // 0x020
    char     fileName[256];       // 0x024
    char     name[256];           // 0x124
    uint64_t policy;              // 0x224, not aligned
    uint8_t  pad22c[24];
    char     directory[256];      // 0x244
    uint8_t  pad344[12];
} __attribute__((packed));
static_assert(sizeof(CCPipeOptions) == 0x350 && offsetof(CCPipeOptions, directory) == 0x244, "CCPipeOptions");

struct CCStreamOptions {
    uint64_t type;                // 0x000
    uint32_t level;               // 0x008
    uint32_t consoleLevel;        // 0x00c
    uint8_t  pad10[0x48];
    char     name[240];           // 0x058
    uint8_t  pad148[0x210];
};
static_assert(sizeof(CCStreamOptions) == 0x358 && offsetof(CCStreamOptions, name) == 0x58, "CCStreamOptions");

class CCPipe {
public:
    static OSObject *withOwnerNameCapacity(IOService *owner, const char *bundle, const char *name, const CCPipeOptions *);
};
class CCStream {
public:
    static OSObject *withPipeAndName(CCPipe *pipe, const char *name, const CCStreamOptions *);
};
class CCLogStream  { public: static const OSMetaClass *const metaClass; };
class CCDataStream { public: static const OSMetaClass *const metaClass; };
class CCFaultReporter {
public:
    static OSObject *withStreamWorkloop(CCDataStream *stream, IOWorkLoop *workLoop);
};
class IO80211FaultReporter {     // com.apple.iokit.IO80211Family: what getFaultReporterFromDriver() must return
public:
    static OSObject *allocWithParams(CCFaultReporter *);
};

// com.apple.iokit.IOSkywalkFamily
class IOSkywalkPacket {               // only the plain functions are used, bound by name; the layout does not matter
public:
    IOReturn prepare(IOSkywalkPacketQueue *, unsigned long long, unsigned);
    uint64_t getDataVirtualAddress() const;
    uint32_t getDataLength() const;
    uint32_t getDataOffset() const;
    IOReturn setDataOffsetAndLength(unsigned short offset, unsigned length);
};
class IOSkywalkNetworkPacket : public IOSkywalkPacket {
public:
    IOReturn setLinkHeaderLength(unsigned char);
};
class IOSkywalkPacketBufferPool {
public:
    IOReturn allocatePacket(IOSkywalkPacket **, unsigned options);    // 1 = do not sleep
    void deallocatePacket(IOSkywalkPacket *);
    struct PoolOptions {
        uint32_t packetCount, bufferCount, bufferSize, maxBuffersPerPacket, memorySegmentSize, flags;
        const void *dmaSpecification;                      // 0x18, null = no DMA mapping
        uint64_t reserved;
    };
    static_assert(sizeof(PoolOptions) == 0x28, "Apple reads the DMA specification at 0x18");
    static OSObject *withName(const char *name, OSObject *owner, unsigned type, const PoolOptions *);
};
class IOSkywalkTxSubmissionQueue {
public:
    IOReturn requestDequeue(void *refcon, unsigned options);          // 1 = only signal, takes no gate
    typedef unsigned (*Action)(OSObject *, IOSkywalkTxSubmissionQueue *, IOSkywalkPacket *const *, unsigned, void *);
    static IOEventSource *withPool(IOSkywalkPacketBufferPool *, unsigned capacity, unsigned id, OSObject *owner,
                                   Action, void *refcon, unsigned options);
};
class IOSkywalkTxCompletionQueue {
public:
    IOReturn enqueuePackets(IOSkywalkPacket *const *, unsigned count, unsigned options);
    typedef unsigned (*Action)(OSObject *, IOSkywalkTxCompletionQueue *, IOSkywalkPacket **, unsigned, void *);
    static IOEventSource *withPool(IOSkywalkPacketBufferPool *, unsigned capacity, unsigned id, OSObject *owner,
                                   Action, void *refcon, unsigned options);
};
class IOSkywalkRxCompletionQueue {
public:
    IOReturn requestEnqueue(void *refcon, unsigned options);          // 1 = only signal, takes no gate
    typedef unsigned (*Action)(OSObject *, IOSkywalkRxCompletionQueue *, IOSkywalkPacket **, unsigned, void *);
    static IOEventSource *withPool(IOSkywalkPacketBufferPool *, unsigned capacity, unsigned id, OSObject *owner,
                                   Action, void *refcon, unsigned options);
};
