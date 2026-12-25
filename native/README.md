# RtlWifiNative (experiment)

Presents the RTL8188FU to macOS as a native Wi-Fi card, so that it can appear in System Settings without the menu bar app.

**State:** compiles and matches the vtables and symbols of the macOS it was built on. 0.1.0, 0.1.1 and 0.1.2 all panicked while starting
(`IONetworkController::start`, `IO80211PeerManager::initWithInterface`, then the clean-up after the packet pool could not
be created); 0.1.3 fixes all three causes and starts without a panic, but macOS never named its interface, because it had the same MAC
address as RtlWifiDriver's (en0). 0.1.4 gives it its own address: it appears as enX and in System Settings, but it never got power, so every request to turn it on or to
scan waited for ever. 0.1.5 makes the controller its power parent: macOS turns the card on and scans, and the networks nearby
reach Apple's Wi-Fi layer, but a scan took 22 s and macOS gives up after 20 s. 0.1.6 comes with a RtlWifiDriver that spends 160 ms on a
channel: scans finish in 4 to 8 s and macOS received 22 networks. While scans run back to back, RtlWifiDriver's own connection (en0)
loses more than half of its packets. System Settings still listed nothing: the card did not declare
that its scans end with an event, so Apple's library asked for the results at once and failed. 0.1.7 declares it: every scan now ends
normally and the settings pane receives the networks, after 18 to 20 s for all channels. The Mac panicked once (18:20 on 2026-12-25) after 0.1.6
had run for 13 minutes: a bad pointer in the kernel's own zone tables, cause unknown.
0.2.0 adds joining, for open and WPA2 personal networks on 2.4 GHz. 0.2.1 joined a WPA2 network
from System Settings on 2026-12-25 and the link stayed up. macOS picks the network and
derives the key, RtlWifiDriver joins with it, and up to 0.2.1 the data went through RtlWifiDriver's own interface (en0), under the adapter's own
address: enX only gave itself a 169.254 address. From 0.3.0 on data moves through enX:
the chip uses enX's address, and en0 stays down while enX is on a network. en0 has to be enabled all the same, because it keeps the
receiver running. Tried on 2026-12-25: about 33 Mbps down and 21 Mbps up.
0.3.1 tells macOS the channel. Without it macOS saved neither the network nor its password. On a network, a scan returns to its channel after
every other one, so that data keeps moving. Sleep, changing the network and unplugging were tried on 2026-12-26.

- It uses Apple's private classes (IO80211Family, IOSkywalkFamily, corecapture). Their layout changes between
  macOS builds, so the kext is generated for the running build and refuses to start on any other.
- It does nothing at boot. `sudo rtl8188ctl native` starts it; a restart turns it off. After unplugging and plugging in the adapter, run it again.
- A mistake in it can panic the Mac. Save your work first.

## Build and check

    native/build.sh

`tools/gen_headers.py` reads the class layouts from the boot kernel collection, and `tools/check_kext.py` compares the
result with them slot by slot. `tools/dis.py` disassembles Apple's functions with names. `tests/nativetest.cpp` covers the message formats.

## Parts

- `src/RtlWifiNativeBridge.h`: all that the two kexts share. RtlWifiDriver keeps the USB adapter and scans and joins on request.
- `include/WclFormat.hpp`: scan and join requests, scan results, join events and channel lists in the format of Apple's Wi-Fi layer.
- `src/RtlWifiNative.cpp`: the controller and its interface. Requests it does not support are logged by name.
