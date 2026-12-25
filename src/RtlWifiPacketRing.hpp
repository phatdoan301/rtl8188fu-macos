#pragma once
#include <stdint.h>

namespace rtl8188f {

// Carries packets between the two kexts. Each side runs with its own gate closed and must never wait for the other's,
// or both wait for ever. So they meet only here: the lock is held for a few instructions and nothing is called under it.
// Afterwards the other side is woken with a signal that does not take its gate.
//
// One thread pushes at a time and one pops at a time, as the two gates ensure. Whoever holds an item owns it: a push
// that returns false leaves it with the caller.
template <typename T, uint32_t kSize, typename Lock>
class PacketRing {
public:
    explicit PacketRing(Lock &lock) : fLock(lock) {}

    // Free places. 0 also asks for a wake-up, see popped().
    uint32_t room() {
        fLock.lock();
        const uint32_t n = fOpen ? kSize - fCount : 0;
        if (n == 0) fWaiting = true;
        fLock.unlock();
        return n;
    }

    bool push(const T &item) {
        fLock.lock();
        const bool ok = fOpen && fCount < kSize;
        if (ok) fItems[(fHead + fCount++) % kSize] = item;
        else    fWaiting = true;
        fLock.unlock();
        return ok;
    }

    bool pop(T &item) {
        fLock.lock();
        const bool ok = fCount > 0;
        if (ok) {
            item = fItems[fHead];
            fHead = (fHead + 1) % kSize;
            fCount--;
        }
        fLock.unlock();
        return ok;
    }

    // To be asked after popping: true if the pushing side found the ring full, stopped, and has to be woken.
    bool popped() {
        fLock.lock();
        const bool wake = fWaiting && fOpen && fCount < kSize;
        if (wake) fWaiting = false;
        fLock.unlock();
        return wake;
    }

    // A new ring is closed. Once close() returns nothing can be added; what is left has to be popped and freed.
    void open()  { set(true); }
    void close() { set(false); }

private:
    void set(bool open) {
        fLock.lock();
        fOpen = open;
        fLock.unlock();
    }

    Lock    &fLock;
    T        fItems[kSize];
    uint32_t fHead = 0, fCount = 0;
    bool     fOpen = false, fWaiting = false;
};

} // namespace rtl8188f
