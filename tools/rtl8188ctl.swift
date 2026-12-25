import Foundation
import IOKit

let args = CommandLine.arguments
guard args.count >= 2 else {
    print("Usage: rtl8188ctl <status|scan|disconnect|native>")
    exit(1)
}

guard let matching = IOServiceMatching("RtlWifiDriver") else { exit(1) }
let service = IOServiceGetMatchingService(0, matching)
if service == 0 {
    print("Error: RtlWifiDriver kext not loaded or RTL8188FU dongle not attached.")
    exit(1)
}
var conn: io_connect_t = 0
guard IOServiceOpen(service, mach_task_self_, 0, &conn) == KERN_SUCCESS else {
    print("Error: Could not open RtlWifiUserClient.")
    exit(1)
}
defer { IOServiceClose(conn); IOObjectRelease(service) }

switch args[1] {
case "status":
    var buf = [UInt8](repeating: 0, count: 88)
    var outSize = buf.count
    let kr = IOConnectCallStructMethod(conn, 0, nil, 0, &buf, &outSize)
    if kr == KERN_SUCCESS {
        buf.withUnsafeBytes { p in
            let abi = p.load(fromByteOffset: 0, as: UInt32.self)
            guard abi == 3 else {
                print("Error: ABI mismatch (expected 3, got \(abi))")
                exit(1)
            }
            let state = p.load(fromByteOffset: 4, as: UInt32.self)
            let ch    = p.load(fromByteOffset: 8, as: UInt32.self)
            let rssi  = p.load(fromByteOffset: 12, as: Int32.self)
            let speed = p.load(fromByteOffset: 16, as: UInt32.self)
            let tx    = p.load(fromByteOffset: 20, as: UInt32.self)
            let rx    = p.load(fromByteOffset: 28, as: UInt32.self)
            print("State: \(state) | Ch: \(ch) | RSSI: \(rssi) dBm | Link: \(speed) Mbps | TX: \(tx) | RX: \(rx)")
        }
    }
case "scan":
    _ = IOConnectCallStructMethod(conn, 1, nil, 0, nil, nil)
    print("Scan triggered.")
case "disconnect":
    _ = IOConnectCallStructMethod(conn, 4, nil, 0, nil, nil)
    print("Disconnected.")
case "native":
    // Starts the experimental RtlWifiNative.kext. Undone by a restart.
    let running = IOServiceGetMatchingService(0, IOServiceMatching("RtlWifiNative"))
    if running == 0 && geteuid() == 0 {
        // After the adapter was unplugged, airportd keeps using its connection to the old card and cannot turn the new
        // one on. launchd starts it again at once.
        let kill = Process()
        kill.executableURL = URL(fileURLWithPath: "/usr/bin/killall")
        kill.arguments = ["airportd"]
        do { try kill.run(); kill.waitUntilExit() } catch { print("Could not restart airportd: \(error.localizedDescription)") }
    }
    IOObjectRelease(running)
    let kr = IOConnectCallStructMethod(conn, 6, nil, 0, nil, nil)
    switch kr {
    case KERN_SUCCESS:
        sleep(3)
        let native = IOServiceGetMatchingService(0, IOServiceMatching("RtlWifiNative"))
        guard native != 0 else {
            print("Request accepted, but RtlWifiNative.kext did not start: it is not loaded, or it refused this macOS version.")
            exit(1)
        }
        IOObjectRelease(native)
        print("Native Wi-Fi started. Restart the Mac to turn it off.")
    case kIOReturnNotPrivileged: print("Run this command with sudo."); exit(1)
    case kIOReturnStillOpen: print("Native Wi-Fi was already started.")
    default: print(String(format: "Error 0x%08x", UInt32(bitPattern: kr))); exit(1)
    }
default:
    print("Unknown command: \(args[1])")
    exit(1)
}
