// SPDX-License-Identifier: BSD-2-Clause-Patent
// The frames of the external display on their way to the GPU, which copies each into one of the display's two buffers
// (ShengExternalDisplay.cpp). The CPU's copy of a frame takes milliseconds, in which the display's work loop answers nobody.
// At most one frame is under way: a swap begins once the one before it is on the screen. Included by the display and by LiuqinGpu.
#pragma once
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOReturn.h>
#include <kern/clock.h>
#include <stdint.h>

// of 32 bits a pixel, in rows, as is the place for it: its offset in the memory of both buffers
struct ExternalFrame {
    uint64_t sequence;
    uint32_t width, height, bytesPerRow, targetBytesPerRow;
    uint64_t target;
};
// The sequences of the external display's frames have this bit, the panel's do not.
constexpr uint64_t kExternalFrame = 1ull << 63;

extern "C" {
// For the client that copies; weak, since a kernel without the external display lacks them. The descriptors are retained, or null.
IOMemoryDescriptor *sheng_ext_frames_memory(void) __attribute__((weak_import));
IOReturn sheng_ext_frames_wait(uint64_t milliseconds, ExternalFrame *) __attribute__((weak_import));
IOMemoryDescriptor *sheng_ext_frames_surface(uint64_t sequence) __attribute__((weak_import));
IOReturn sheng_ext_frames_done(uint64_t sequence, IOReturn status) __attribute__((weak_import));
void sheng_ext_frames_abandon(void) __attribute__((weak_import));       // the client is gone: the display copies again
}

class ExternalFrames {
    IOLock *lock;
    IOMemoryDescriptor *target, *surface;
    ExternalFrame frame;
    uint64_t last;
    bool taken, offered, delivered;

    void clear() {
        if (surface) surface->release();
        surface = nullptr;
        offered = delivered = false;
    }

public:
    // Before anything else, once. MEMORY is retained.
    bool begin(IOMemoryDescriptor *memory) {
        if (lock) return target != nullptr;
        IOLock *made = IOLockAlloc();
        if (!made) return false;
        memory->retain();
        target = memory;
        __atomic_store_n(&lock, made, __ATOMIC_RELEASE);
        return true;
    }
    bool begun() const { return __atomic_load_n(&lock, __ATOMIC_ACQUIRE) != nullptr; }
    IOMemoryDescriptor *memory() {
        if (!begun()) return nullptr;
        target->retain();
        return target;
    }

    // The display's side. Zero when nobody takes frames; else the number done() gives back.
    uint64_t offer(IOMemoryDescriptor *of, ExternalFrame what) {
        if (!begun()) return 0;
        IOLockLock(lock);
        uint64_t sequence = 0;
        if (taken && !offered) {
            what.sequence = sequence = kExternalFrame | ++last;
            frame = what;
            of->retain();
            surface = of;
            offered = true;
            IOLockWakeup(lock, this, false);
        }
        IOLockUnlock(lock);
        return sequence;
    }
    void withdraw() {
        if (!begun()) return;
        IOLockLock(lock);
        clear();
        IOLockUnlock(lock);
    }

    // The client's.
    IOReturn wait(uint64_t milliseconds, ExternalFrame *out) {
        if (!begun()) return kIOReturnNotReady;
        uint64_t until = 0;
        clock_interval_to_deadline(static_cast<uint32_t>(milliseconds > 1000 ? 1000 : milliseconds), 1000000u, &until);
        IOLockLock(lock);
        taken = true;
        IOReturn result = kIOReturnSuccess;
        while (!offered || delivered) {
            if (!taken) { result = kIOReturnAborted; break; }
            if (IOLockSleepDeadline(lock, this, __OSAbsoluteTime(until), THREAD_ABORTSAFE) != THREAD_AWAKENED && (!offered || delivered)) {
                result = kIOReturnTimeout;
                break;
            }
        }
        if (result == kIOReturnSuccess) {
            delivered = true;
            *out = frame;
        }
        IOLockUnlock(lock);
        return result;
    }
    IOMemoryDescriptor *delivered_surface(uint64_t sequence) {
        if (!begun()) return nullptr;
        IOLockLock(lock);
        IOMemoryDescriptor *of = offered && delivered && frame.sequence == sequence ? surface : nullptr;
        if (of) of->retain();
        IOLockUnlock(lock);
        return of;
    }
    bool finish(uint64_t sequence) {
        if (!begun()) return false;
        IOLockLock(lock);
        const bool known = offered && delivered && frame.sequence == sequence;
        if (known) clear();
        IOLockUnlock(lock);
        return known;
    }
    // The number of the frame that nobody will copy now, or zero.
    uint64_t abandon() {
        if (!begun()) return 0;
        IOLockLock(lock);
        taken = false;
        const uint64_t sequence = offered ? frame.sequence : 0;
        clear();
        IOLockWakeup(lock, this, false);
        IOLockUnlock(lock);
        return sequence;
    }
};
