/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef LIUQIN_USB_LOG_H
#define LIUQIN_USB_LOG_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
enum {UsbLogDmaBytes = 32768};   /* one contiguous piece, 4096-aligned */
/* The controller's registers from its base, powered and in the device role, and the memory it may reach at dma_address. */
void liuqin_usb_log_start(volatile uint32_t *core, void *dma, uint64_t dma_address);
/* The port given up for the host role, and taken back once the core is reset and in the device role. 0, or below 0 when it did not work. */
int liuqin_usb_log_pause(void);
int liuqin_usb_log_resume(void);
#ifdef __cplusplus
}
#endif
#endif
