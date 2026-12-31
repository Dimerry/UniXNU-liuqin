/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* UsbLogSession.h over the real drivers/QcomXnuUsbDebug/usb/Dwc3.c and the register model of that component's own test: what a
 * terminal receives, and what it may ask for. Run by scripts/check-usb-log.py. */
#define main component_test
#include "tests/test_dwc3.c"
#undef main
#include "../UsbLogSession.h"

static char ring[256];
static struct usb_log_messages buffer = {0, sizeof ring, 0, 0, ring}, *current = &buffer;
static char panic_text[2048];
static struct usb_log session;
static char received[65536];
static size_t received_bytes;
static unsigned restarts;

static int restart(char *text, unsigned room) {++restarts; snprintf(text, room, "reset refused: open=%d", 2); return 2;}
static void message(const char *text) {
    for (; *text; ++text) {buffer.bytes[buffer.next++] = *text; if (buffer.next == buffer.size) buffer.next = 0;}
}
/* The host takes every packet the port offers. */
static void run(unsigned polls) {
    while (polls--) {
        usb_log_poll(&session);
        while (eptrb(5)->ctrl & DWC3_TRB_CTRL_HWO) {
            const size_t n = eptrb(5)->size & DWC3_TRB_SIZE_MASK;
            assert(received_bytes + n < sizeof received);
            memcpy(received + received_bytes, dma + 8192 + 5 * 4096, n);
            received_bytes += n;
            complete(5, 0);
        }
    }
}
static int got(const char *want) {
    received[received_bytes] = 0;
    const int same = received_bytes == strlen(want) && !memcmp(received, want, received_bytes);
    if (!same) printf("received %zu: \"%s\"\nwanted   %zu: \"%s\"\n", received_bytes, received, strlen(want), want);
    received_bytes = 0;
    return same;
}
static void type(const char *text) {
    memcpy(dma + 8192 + 4 * 4096, text, strlen(text));
    complete(4, 4096u - (unsigned)strlen(text));
}
static void bus_reset(void) {
    event(1u | (DWC3_DEVT_USBRST << 8));
    event(1u | (DWC3_DEVT_CONNECTDONE << 8));
    assert(dwc3_poll(dev, 32) == 2);
}
static void terminal(unsigned dtr) {setup(0x21, 0x22, dtr ? 3 : 0, 0, 0); status_in(DWC3_TRBCTL_CONTROL_STATUS2);}
static void plug(void) {bus_reset(); setup(0, 9, 1, 0, 0); status_in(DWC3_TRBCTL_CONTROL_STATUS2);}

int main(void) {
    regs[DWC3_GSNPSID / 4] = 0x33313130;   /* what this model's controller reads */
    regs[DWC3_GHWPARAMS1 / 4] = 1u << 15;
    regs[DWC3_GHWPARAMS3 / 4] = (32 << 12) | (16 << 18);
    regs[DWC3_DSTS / 4] = DWC3_DSTS_DEVCTRLHLT;
    assert(dwc3_init(context, sizeof context, &platform, &identity, dma, dma_bus, sizeof dma) == 0 && dwc3_start(dev) == 0);
    session = (struct usb_log){.port = dev, .messages = &current, .panic_text = panic_text, .panic_room = sizeof panic_text, .restart = restart};

    message("boot 1\nboot 2\n");
    run(3);
    plug(); run(3);
    assert(got(""));                               /* nobody listens yet */
    terminal(1); run(3);
    assert(got("boot 1\nboot 2\n"));               /* what was printed before the terminal opened, without the unused bytes */
    message("boot 3\n"); run(2);
    assert(got("boot 3\n"));
    run(20);
    assert(got(""));
    puts("PASS: messages from before the port was open, then new ones, each once");

    char want[1024] = "";
    for (unsigned i = 0; i < 40; ++i) {            /* 520 bytes through a 256-byte buffer */
        char line[16];
        snprintf(line, sizeof line, "line %06u\n", i);
        message(line); strcat(want, line); run(1);
    }
    run(2);
    assert(got(want));
    terminal(0); run(2);
    message("while closed\n"); run(5);
    assert(got(""));
    terminal(1); run(3);
    received[received_bytes] = 0;
    assert(received_bytes == sizeof ring && strstr(received, "line 000039\nwhile closed\n") == received + sizeof ring - 25);
    received_bytes = 0;
    puts("PASS: the buffer wraps, and a terminal that opens again gets all it still holds");

    static char larger[1024];
    memcpy(larger, "kept\n", 5);
    buffer.bytes = larger; buffer.size = sizeof larger; buffer.next = 5;
    run(3);
    assert(got("kept\n"));
    message("after\n"); run(3);
    assert(got("after\n"));
    puts("PASS: the kernel replaces its buffer by a larger one");

    type("reboot\n"); run(3);
    assert(got("\n[usb log] the only command is: fastboot\n") && restarts == 0);
    type("fastboot and forty more characters on the same line\n"); run(3);
    assert(got("\n[usb log] the only command is: fastboot\n") && restarts == 0);
    type("fast"); run(2); type("boot\r\n"); run(3);
    assert(got("\n[usb log] reset refused: open=2\n") && restarts == 1);
    type("\r\n\n"); run(2);
    assert(got("") && restarts == 1);
    puts("PASS: one command, whole lines only");

    message("last line\n"); strcpy(panic_text, "UFS ROOT"); run(20);
    assert(got("last line\n"));                    /* still growing */
    strcat(panic_text, " FAILURE"); run(UsbLogPanicPolls - 5);
    assert(got(""));
    run(20);
    assert(got("\n[panic] UFS ROOT FAILURE\n[panic end]\n"));
    message("other CPU\n"); run(100);
    assert(got("other CPU\n"));
    terminal(0); run(2); terminal(1); run(100);
    assert(got("kept\nafter\nlast line\nother CPU\n\n[panic] UFS ROOT FAILURE\n[panic end]\n"));
    puts("PASS: the panic text once it is whole, after the messages, and again for a terminal that opens later");

    memset(panic_text, 'p', sizeof panic_text);    /* no NUL: bounded by its size */
    session.panic_polls = 0; run(100);
    assert(received_bytes == sizeof panic_text + strlen("\n[panic] \n[panic end]\n"));
    received_bytes = 0;

    event(1u | (DWC3_DEVT_EVNTOVERFLOW << 8));
    usb_log_poll(&session);
    assert(session.errors == 1);
    producer = 0;                                  /* dwc3_recover starts the event ring over */
    message("after the error\n");
    plug(); terminal(1); run(5);
    received[received_bytes] = 0;
    assert(strstr(received, "after the error\n"));
    puts("PASS: a controller error does not end the port");

    received_bytes = 0; panic_text[0] = 0;         /* liuqin_usb_log_pause and _resume: a dock had the controller meanwhile */
    assert(dwc3_stop(dev) == 0 && !(regs[DWC3_DCTL / 4] & DWC3_DCTL_RUN_STOP));
    message("dock\n");
    producer = 0;
    assert(dwc3_init(context, sizeof context, &platform, &identity, dma, dma_bus, sizeof dma) == 0 && dwc3_start(dev) == 0);
    session.open = 0;
    run(3);
    assert(got(""));
    plug(); terminal(1); run(5);
    received[received_bytes] = 0;
    assert(strstr(received, "kept\nafter\n") == received && strstr(received, "after the error\ndock\n"));
    puts("PASS: the port comes back after the host role, and a terminal gets everything from the start");
    return 0;
}
