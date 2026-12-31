// SPDX-License-Identifier: BSD-2-Clause-Patent
// usb=4: the kernel's messages on a serial port of the USB cable, in place of Apple's USB stack, for starts that stop before anything on
// the tablet can show its log. UsbProbe.cpp starts it once the controller has power, clocks and its PHY; the USB side is
// drivers/QcomXnuUsbDebug (polled, no interrupts), and UsbLogSession.h says what goes over the port. While a dock or another peripheral is
// on the port, Apple's host stack has the controller (QcomDwc3) and the log waits.
#include <IOKit/IOLib.h>
#include <kern/processor.h>
#include <kern/thread.h>
#include "UsbLog.h"
#include "UsbLogSession.h"

enum {Cpus = 8, Pollers = 2, PollMs = 2};

extern struct usb_log_messages *msgbufp;
extern char boot_progress_panic_text[2048] __attribute__((weak_import));
extern int boot_reset_bootloader(char *, unsigned) __attribute__((weak_import));

static uint8_t port_context[DWC3_CONTEXT_BYTES] __attribute__((aligned(DWC3_CONTEXT_ALIGNMENT)));
static struct usb_log session;
static unsigned session_busy;   // whoever has set it has the port
static struct dwc3_platform port_platform;
static void *port_dma;
static uint64_t port_dma_address;

static uint32_t port_read(void *core, uint32_t offset) {return ((volatile uint32_t *)core)[offset / 4];}
static void port_write(void *core, uint32_t offset, uint32_t value) {
    ((volatile uint32_t *)core)[offset / 4] = value;
    __asm__ volatile("dsb sy" ::: "memory");
}
static void port_delay(void *core, uint32_t us) {(void)core; IODelay(us);}
static void port_barrier(void *core) {(void)core; __asm__ volatile("dsb sy" ::: "memory");}
// Written back before the controller reads, dropped before the CPU does: right whether or not the bus is coherent for this master.
static void port_sync(void *core, void *cpu, size_t bytes, enum dwc3_sync_direction direction) {
    (void)core; (void)direction;
    const uintptr_t end = (uintptr_t)cpu + bytes;
    __asm__ volatile("dsb sy" ::: "memory");
    for (uintptr_t at = (uintptr_t)cpu & ~(uintptr_t)63; at < end; at += 64) __asm__ volatile("dc civac, %0" :: "r"(at) : "memory");
    __asm__ volatile("dsb sy" ::: "memory");
}

// Two threads on two CPUs take turns. A panic stops one CPU with its interrupts masked, and a thread that went to sleep there never
// wakes: its timer is that CPU's. The other thread then still sends what the panic said.
static void poller(void *cpu, wait_result_t result) {
    (void)result;
    thread_set_thread_name(current_thread(), "liuqin_usb_log");
    thread_bind(cpu_to_processor((int)(uintptr_t)cpu));
    for (;;) {
        IOSleep(PollMs);
        if (__atomic_exchange_n(&session_busy, 1u, __ATOMIC_ACQUIRE)) continue;
        usb_log_poll(&session);
        __atomic_store_n(&session_busy, 0u, __ATOMIC_RELEASE);
    }
}

static int port_open(void) {
    static const struct dwc3_identity identity = {0x1209, 0x0001, "UniXNU", "liuqin kernel log", "LIUQINLOG"};
    const int rc = dwc3_init(port_context, sizeof port_context, &port_platform, &identity, port_dma, port_dma_address, UsbLogDmaBytes);
    return rc ? rc : dwc3_start(session.port);
}

// The controller leaves for the host role: the threads find the port taken until liuqin_usb_log_resume. The caller resets the core next,
// so that a transfer that does not end here ends there.
int liuqin_usb_log_pause(void) {
    for (unsigned i = 0; __atomic_exchange_n(&session_busy, 1u, __ATOMIC_ACQUIRE); ++i) {
        if (i == 1000) return -1;   // a poll takes far less, but for a thread on a CPU that stopped
        IOSleep(1);
    }
    const int rc = dwc3_stop(session.port);
    if (rc) IOLog("[usb log] stopped with %d\n", rc);
    return 0;
}

// The core is in the device role again, reset. A terminal that opens the port gets everything from the start, as after a cable.
int liuqin_usb_log_resume(void) {
    int rc = -1;
    for (unsigned i = 0; rc && i < 3; ++i) {
        if (i) IOSleep(20);
        rc = port_open();
    }
    session.open = 0;
    __atomic_store_n(&session_busy, 0u, __ATOMIC_RELEASE);
    return rc;
}

void liuqin_usb_log_start(volatile uint32_t *core, void *dma, uint64_t dma_address) {
    port_platform = (struct dwc3_platform){(void *)(uintptr_t)core, port_read, port_write, port_delay, port_sync, port_barrier, NULL};
    port_dma = dma;
    port_dma_address = dma_address;
    session.port = (struct dwc3 *)(void *)port_context;
    session.messages = &msgbufp;
    if (&boot_progress_panic_text) {session.panic_text = boot_progress_panic_text; session.panic_room = sizeof boot_progress_panic_text;}
    if (&boot_reset_bootloader) session.restart = boot_reset_bootloader;
    const int rc = port_open();
    unsigned started = 0;
    for (int cpu = 0; !rc && cpu < Cpus && started < Pollers; ++cpu) {
        const processor_t p = cpu_to_processor(cpu);
        thread_t thread;
        // A thread bound to a CPU that is not up would never run.
        if (p == PROCESSOR_NULL || p->state < PROCESSOR_IDLE ||
            kernel_thread_start(poller, (void *)(uintptr_t)cpu, &thread) != KERN_SUCCESS) continue;
        thread_deallocate(thread);
        ++started;
    }
    IOLog("[usb log] controller %08x, start %d, %u threads\n", core[0xc120 / 4], rc, started);
}
