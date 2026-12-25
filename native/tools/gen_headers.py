#!/usr/bin/env python3
"""Generates native/include/AppleWifi15.hpp and InfraProtocolStubs.inc from the vtables of the running macOS.

Mangled names carry no return types, so those come from RET below; anything not listed is IOReturn.
check_kext.py compares the built kext with Apple's vtables slot by slot afterwards."""
import os, re, subprocess, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from kc import Collection, demangle

CLASSES = [  # class, superclass, abstract, class whose names are used for pure slots
    ('IO80211WorkQueue', 'IOWorkLoop', False, None),
    ('IO80211Controller', 'IOEthernetController', True, 'AppleBCMWLANCore'),
    ('IOSkywalkInterface', 'IOService', True, 'AppleBCMWLANSkywalkInterface'),
    ('IOSkywalkNetworkInterface', 'IOSkywalkInterface', True, 'AppleBCMWLANSkywalkInterface'),
    ('IOSkywalkEthernetInterface', 'IOSkywalkNetworkInterface', True, 'AppleBCMWLANSkywalkInterface'),
    ('IO80211SkywalkInterface', 'IOSkywalkEthernetInterface', True, 'AppleBCMWLANSkywalkInterface'),
    ('IO80211InfraInterface', 'IO80211SkywalkInterface', True, 'AppleBCMWLANSkywalkInterface'),
    ('IO80211InfraProtocol', 'IO80211InfraInterface', True, 'AppleBCMWLANSkywalkInterface'),
]
RET = {
    'void': '''free stop joinPMtree  enableAllInterrupts disableAllInterrupts requestPacketTx
        dataLinkLayerAttachComplete setWoWEnabled setDataPathState setScanningState postMessage updateLinkStatus
        handleClose postMessageIOUC powerOnNotification powerOffNotification statsDump updateRxCounter
        setDebugFlags setLQM logTxPacket logTxCompletionPacket recordOutputPackets recordOutputPacket
        recordCompletionPackets commandWakeup debugStateInit deferBSDAttach setRunningState clientDisconnect
        finalizeBSDInterface removePacketQueue flushPacketQueues''',
    'bool': '''init start willTerminate didTerminate handleOpen handleIsOpen createWorkLoop
        requiresExplicitMBufRelease isCommandProhibited detachInterface shouldLog wowEnabled isInterfaceEnabled
        isChipInterfaceReady isDebounceOnGoing linkState isTerminating createPeerManager
        wasDynSARInFailSafeMode setLinkState createWorkQueue attachInterface isIOUCPipeOpened''',
    'const char *': 'stringFromReturn getBSDNamePrefix getBSDName classNameOverride',
    'int': 'errnoFromReturn initBSDInterfaceParameters processBSDCommand processInterfaceCommand commandSleep bpfOutputPacket',
    'UInt32': '''getFeatures getMaxTransferUnit getMinPacketSize getHardwareAssists getInterfaceFamily
        getInterfaceSubFamily getInitialMedia getFeatureFlags getTxDataOffset getBSDUnitNumber pendingPackets
        packetSpace flowIdSupported hardwareOutputQueueDepth getDataQueueDepth getTxHeadroom getTxQueueDepth
        getRxQueueCapacity getNumTxQueues requestQueueSizeAndTimeout getActionFramePoolCapacity''',
    'unsigned long': 'maxCapabilityForDomainState initialPowerStateForDomainState getEventPipeSize',
    'const OSString *': 'newVendorString newModelString',
    'IOWorkLoop *': 'getWorkLoop',
    'IOThread': 'getThread',
    'IO80211Controller *': 'getController',
    'IO80211SkywalkInterface *': 'getPrimarySkywalkInterface',
    'IO80211WorkQueue *': 'getWorkQueue',
    'CCLogStream *': 'getLogger',
    'void *': '''getFaultReporterFromDriver getIO80211CommandGate getPostOffice allocIO80211RecursiveLock
        requestFlowQueue getDriverTextLog getRxCompQueue getTxCompQueue getTxSubQueue getMultiCastQueue
        getScanManager createPeer findPeer findOrCreateFlowQueue findOrCreateFlowQueueWithCache findExistingFlowQueue
        getP2PSkywalkPeerMgr getSelfMacAddr getPacketPool getTxPacketPool getRxPacketPool getRingMD
        createVirtualInterface getBSDInterface getWorkerMatchingDict createLinkQualityMonitor''',
}
ret = {}
for t, names in RET.items():
    for n in names.split():
        ret[n] = t
# Names whose type depends on the class
SPECIAL = {('IO80211SkywalkInterface', 'init', '(IOService*, ether_addr*)'): 'bool'}
BASE_TYPES = {'void', 'bool', 'char', 'int', 'long', 'unsigned', 'short', 'const', 'signed', 'double', 'float'}
KNOWN = {'OSObject', 'OSDictionary', 'OSString', 'OSSymbol', 'OSNumber', 'OSArray', 'OSData', 'OSMetaClass', 'IOService',
         'IOWorkLoop', 'IOUserClient', 'IOMemoryDescriptor', 'IOEventSource', 'IOCommandGate', 'IOEthernetAddress',
         'IOReportChannelList', 'IONetworkInterface', 'IOOutputQueue'}
ENUMS = {'IO80211CountryCodeOp', 'IO80211FeatureCode', 'IO80211LinkState', 'apple80211_wme_ac'}
CXX = {'IO80211CountryCodeOp': 'enum %s : UInt32;', 'IO80211FeatureCode': 'enum %s : UInt32;',
       'IO80211LinkState': 'enum %s : UInt32;', 'apple80211_wme_ac': 'enum %s : UInt32;'}


def split(d):
    m = re.match(r'(\w+)::(~?\w+)(\(.*\))( const)?$', d)
    return m.groups() if m else None


def main():
    kc = Collection()
    out, types, sizes, stubs = [], set(), [], []
    gen = {c[0] for c in CLASSES}
    for cls, sup, abstract, names in CLASSES:
        v = kc.vtable(cls)
        base = len(kc.vtable(sup))
        impl = demangle(kc.vtable(names)) if names else None
        d = demangle(v)
        lines = []
        for i, s in enumerate(d):
            if 'pure_virtual' in s:
                if i < base:
                    continue                                  # already declared by the superclass
                g = split(impl[i])
                if not g:
                    sys.exit('no name for pure slot %d of %s' % (i, cls))
                own, pure = True, True
            else:
                g = split(s)
                own, pure = bool(g) and g[0] == cls, False
            if not own or g[1].startswith('~') or g[1] == 'getMetaClass':
                continue
            _, name, args, const = g
            for w in re.findall(r'[A-Za-z_]\w*', re.sub(r'\w+::', '', args)):
                types.add(w)
            r = ret.get(name, 'void' if name.startswith('_RESERVED') else 'IOReturn')
            a = args.replace('__va_list_tag*', 'va_list').replace('IOSkywalkNetworkInterface::', '')
            if pure and cls == 'IO80211InfraProtocol' and name not in IMPLEMENTED:
                stubs.append('    IOReturn %s%s%s override { return unsupported("%s"); }' % (name, a, const or '', name))
            lines.append('    virtual %s %s%s%s%s;  // %d' % (r, name, a, const or '', ' = 0' if pure else '', i))
        out.append((cls, sup, abstract, lines))
        sizes.append((cls, kc.size(cls), kc.size(sup), len(v)))
    fwd = sorted(t for t in types if t not in BASE_TYPES | KNOWN | gen and t not in ENUMS and not t.startswith('__va_list')
                 and t not in ('RegistrationInfo', 'IOSkywalkTSOOptions'))
    inc = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'include')
    byval = sorted({t for l in stubs for t in re.findall(r'[(,] ?(\w+)(?=[,)])', l)} - BASE_TYPES - ENUMS)
    with open(os.path.join(inc, 'InfraProtocolStubs.inc'), 'w') as f:
        f.write('// Generated by native/tools/gen_headers.py. Do not edit.\n' + '\n'.join(stubs) + '\n')
    uname = subprocess.run(['uname', '-v'], capture_output=True, text=True, check=True).stdout
    xnu = re.search(r'xnu-[^/~]+', uname).group(0)
    pipe = demangle(kc.vtable('CCLogPipe')), demangle(kc.vtable('CCDataPipe')), demangle(kc.vtable('CCPipe'))
    slot = pipe[2].index('CCPipe::startPipe()')
    assert all(p[slot].endswith('::startPipe()') for p in pipe)
    with open(os.path.join(inc, 'KernelBuild.inc'), 'w') as f:
        f.write('// Generated by native/tools/gen_headers.py. Do not edit.\n'
                'static const char kSupportedXnu[] = "%s";\nenum { kStartPipeSlot = %d };\n' % (xnu, slot))
    hpp = open(os.path.join(inc, 'AppleWifi15.hpp'), 'w')
    p = lambda *a: print(*a, file=hpp)
    p('// Generated by native/tools/gen_headers.py. Do not edit.')
    p('// Layout of Apple\'s private Wi-Fi classes in macOS 15 as found on the build machine.')
    p('#pragma once\n#include "AppleWifiBase.hpp"\n')
    for t in byval:
        p('struct %s { uint64_t opaque[8]; };    // passed by value and ignored' % t)
    for t in fwd:
        if t in byval or t in ('apple80211_channel', 'ether_addr'):
            continue
        p('struct %s;' % t if t[0].islower() or t.startswith('_') or t in STRUCTS else 'class %s;' % t)
    for e in sorted(ENUMS):
        p(CXX[e] % e)
    p('')
    for cls, *_ in out:
        p('class %s;' % cls)
    for (cls, sup, abstract, lines), (_, size, ssize, n) in zip(out, sizes):
        p('\nclass %s : public %s {' % (cls, sup))
        p('    OSDeclare%sStructors(%s)' % ('Abstract' if abstract else 'Default', cls))
        p('public:\n    enum { kAppleVtableSlots = %d };' % n)
        p('#include "extra/%s.inc"' % cls)
        p('\n'.join(lines))
        if size > ssize:
            p('private:\n    uint8_t fOpaque_%s[%d];' % (cls, size - ssize))
        p('};')
        p('static_assert(sizeof(%s) == %d, "%s layout");' % (cls, size, cls))


# Implemented by hand in native/src/RtlWifiNative.cpp; every other request of the protocol answers "unsupported"
IMPLEMENTED = {'setMacAddress', 'getCHANNEL', 'getRSSI', 'getRATE', 'getMCS', 'getSUPPORTED_CHANNELS', 'getHW_SUPPORTED_CHANNELS', 'getCHANNELS_INFO', 'getOP_MODE',
               'getHW_ADDR', 'getNSS', 'getPOWERSAVE', 'setPOWERSAVE', 'setWCL_SCAN_REQ', 'setWCL_SCAN_ABORT',
               'setWCL_ASSOCIATE', 'setWCL_JOIN_ABORT', 'setWCL_LEAVE_NETWORK', 'setWCL_LINK_STATE_UPDATE',
               'setWCL_LINK_UP_DONE', 'getWCL_BSS_INFO', 'getWCL_EXTENDED_BSS_INFO', 'getWCL_LOW_LATENCY_INFO',
               'setWCL_UPDATE_FAST_LANE', 'setWCL_WNM_OPS'}

STRUCTS = {'TxSubmissionDequeueStats', 'TxCompletionEnqueueStats', 'PacketSkywalkScratch', 'FlowIdMetadata',
           'IO80211InterfaceAVCAdvisory', 'userPrintCtx'}
main()
