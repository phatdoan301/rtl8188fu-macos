// Host test for the packet ring between the two kexts:
// clang++ -std=c++14 -pthread -Wall -Wextra -Werror tests/ringtest.cpp, also with -fsanitize=thread and address,undefined
#include <atomic>
#include <cassert>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>
#include <unistd.h>
#include "../src/RtlWifiPacketRing.hpp"

static std::atomic<int> gLive{0};
struct Packet {
    uint32_t seq, check;
    explicit Packet(uint32_t s) : seq(s), check(~s) { gLive++; }
    ~Packet() { assert(check == ~seq); check = 0; gLive--; }
};

// Like requestEnqueue(nullptr, 1) and an interrupt event source: counts and wakes, takes no gate
class Signal {
public:
    void raise() { { std::lock_guard<std::mutex> l(fM); fRaised = true; } fCv.notify_one(); }
    void wait()  { std::unique_lock<std::mutex> l(fM); fCv.wait(l, [this] { return fRaised; }); fRaised = false; }
private:
    std::mutex fM;
    std::condition_variable fCv;
    bool fRaised = false;
};

using Ring = rtl8188f::PacketRing<Packet *, 16, std::mutex>;

static uint32_t drain(Ring &r) {
    uint32_t n = 0;
    for (Packet *p; r.pop(p); n++) delete p;
    return n;
}

static void singleThread() {
    std::mutex m;
    Ring r(m);
    Packet *p = new Packet(0), *q = nullptr;
    assert(!r.push(p) && r.room() == 0 && !r.pop(q) && !r.popped());         // closed until opened
    r.open();
    assert(r.popped() && !r.popped());                                       // who asked while it was closed is woken once
    assert(r.room() == 16 && r.push(p) && r.pop(q) && q == p);
    delete p;
    for (uint32_t round = 0; round < 5; round++) {                           // wraps around
        for (uint32_t i = 0; i < 16; i++) assert(r.push(new Packet(i)));
        assert(!r.popped());                                                 // full, but nobody was turned away
        assert(r.room() == 0 && !r.popped());                                // turned away, but still full
        for (uint32_t i = 0; i < 11; i++) { assert(r.pop(q) && q->seq == i); delete q; }
        assert(r.popped() && !r.popped() && r.room() == 11);
        for (uint32_t i = 11; i < 16; i++) { assert(r.pop(q) && q->seq == i); delete q; }
    }
    assert(r.push(new Packet(1)));
    r.close();
    p = new Packet(2);
    assert(!r.push(p));
    delete p;
    assert(drain(r) == 1 && gLive == 0);
}

// macOS side: work queue gate, sends and receives. Driver side: USB gate, the same the other way round.
// Sending waits for room; received packets are dropped when macOS does not keep up. stopAfter = 0: everything arrives.
static void twoGates(uint32_t packets, uint32_t stopAfter) {
    std::mutex toAirLock, toHostLock, workQueueGate, usbGate;
    Ring toAir(toAirLock), toHost(toHostLock);
    Signal macos, driver;
    std::atomic<bool> stop{false}, sent{false}, received{false};
    std::atomic<uint32_t> arrived{0};
    toAir.open();
    toHost.open();

    std::thread macosSide([&] {
        uint32_t next = 0, last = 0;
        while (!stop) {
            bool wait;
            {
                std::lock_guard<std::mutex> gate(workQueueGate);
                Packet *p;
                uint32_t n = toAir.room();
                for (; n && next < packets; n--) {
                    p = new Packet(next++);
                    if (toAir.push(p)) continue;
                    delete p;                                                // only closing takes a free place away
                    assert(stopAfter);
                    break;
                }
                driver.raise();
                while (toHost.pop(p)) { assert(p->seq >= last); last = p->seq + 1; delete p; }
                wait = n == 0 || next == packets;
                if (next == packets) sent = true;
                if (received && sent) return;
            }
            if (wait) macos.wait();
        }
    });
    std::thread driverSide([&] {
        uint32_t expected = 0, seq = 0;
        while (!stop) {
            int i = 0;
            {
                std::lock_guard<std::mutex> gate(usbGate);
                Packet *p;
                for (; i < 5 && toAir.pop(p); i++) { assert(p->seq == expected); expected++; delete p; }
                if (toAir.popped()) macos.raise();
                for (int k = 0; k < 7; k++) {
                    Packet *r = new Packet(seq++);
                    if (!toHost.push(r)) delete r;
                }
                arrived = expected;
                if (expected == packets) { received = true; macos.raise(); return; }
                macos.raise();
            }
            if (i < 5) driver.wait();                                        // the ring was empty
        }
    });
    if (stopAfter) {                                                         // unplugged in the middle
        usleep(stopAfter);
        toAir.close();
        toHost.close();
        stop = true;
        macos.raise();
        driver.raise();
    }
    macosSide.join();
    driverSide.join();
    toAir.close();
    toHost.close();
    drain(toAir);
    drain(toHost);
    assert(gLive == 0);
    assert(stopAfter || arrived == packets);
}

int main() {
    alarm(50);                                                               // a lost wake-up or a deadlock never ends
    singleThread();
    twoGates(100000, 0);
    for (uint32_t i = 1; i <= 300; i++) twoGates(1u << 30, i * 3);
    puts("packet ring tests passed");
}
