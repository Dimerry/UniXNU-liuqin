/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* The encoder's secure memory. The VPU 2.0 reads the encoder's ARP buffer (rate control's state) through a stream of its own, the secure
 * non-pixel one (0x2184, mask 0x400), in every session, protected content or not. The hypervisor walks that stream with the rights of
 * the owner CP_NON_PIXEL, so the buffer has to belong to that owner and the tables that translate it have to be readable by it; the
 * address has to lie in the non-pixel range the firmware is told of (0x01000000 to 0x25800000). With the buffer among the others, the
 * first encoded picture ended in a bus error (HFI_SYS_ERROR_NOC) that stopped the whole chip.
 *
 * Here: what the secure world's "assign memory" call is given (qcom_scm_assign_mem) and the pieces of the region. No kernel in it. */
#ifndef LIUQIN_VIDEO_SECURE_H
#define LIUQIN_VIDEO_SECURE_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define LIUQIN_VIDEO_SECURE_SID 0x2184u
#define LIUQIN_VIDEO_SECURE_END 0x25800000u      /* the region ends where the non-pixel range does, as the vendor's allocator puts it */
#define LIUQIN_VIDEO_SECURE_BYTES 0x00100000u
#define LIUQIN_VIDEO_SECURE_PIECE 0x00040000u    /* one session's; the buffer has 204800 bytes */
#define LIUQIN_VIDEO_SECURE_PIECES (LIUQIN_VIDEO_SECURE_BYTES / LIUQIN_VIDEO_SECURE_PIECE)

enum {LiuqinVmHlos = 3, LiuqinVmNonPixel = 11, LiuqinPermWrite = 2, LiuqinPermRead = 4};
#define LIUQIN_SCM_MP_ASSIGN 0x16u
/* seven arguments: the list of regions, its size, the owners before, their size, the owners after, their size, 0 (pointers read only) */
#define LIUQIN_SCM_ASSIGN_ARGINFO 0x1117u
#define LIUQIN_VIDEO_ASSIGN_BYTES 256u
struct liuqin_video_owner {uint32_t vm, rights;};
struct liuqin_video_assign {uint64_t a, b, c, more;};   /* the first three arguments and the address of the other four */

/* Fills page (LIUQIN_VIDEO_ASSIGN_BYTES at the physical address at, 64-byte aligned) for bytes at region to go from HLOS alone to the
 * new owners, two at most. */
static inline bool liuqin_video_assign_fill(uint8_t *page, uint64_t at, uint64_t region, uint64_t bytes, const struct liuqin_video_owner *to,
                                            unsigned count, struct liuqin_video_assign *call)
{
    if (!page || !at || (at & 63) || !bytes || ((region | bytes) & 4095) || !to || !count || count > 2) return false;
    memset(page, 0, LIUQIN_VIDEO_ASSIGN_BYTES);
    const uint32_t from = LiuqinVmHlos;
    memcpy(page, &from, 4);
    memcpy(page + 64, &region, 8);
    memcpy(page + 72, &bytes, 8);
    for (unsigned i = 0; i < count; ++i) memcpy(page + 128 + i * 24, &to[i], 8);   /* then the context, its size and a gap, all 0 */
    const uint64_t more[4] = {4, at + 128, count * UINT64_C(24), 0};
    memcpy(page + 192, more, sizeof more);
    call->a = at + 64; call->b = 16; call->c = at; call->more = at + 192;
    return true;
}
/* One free piece of the region: its device address, 0 when all are taken. */
static inline uint32_t liuqin_video_secure_take(uint32_t *taken, uint32_t bytes)
{
    if (!bytes || bytes > LIUQIN_VIDEO_SECURE_PIECE) return 0;
    for (unsigned i = 0; i < LIUQIN_VIDEO_SECURE_PIECES; ++i) {
        if (*taken & 1u << i) continue;
        *taken |= 1u << i;
        return LIUQIN_VIDEO_SECURE_END - LIUQIN_VIDEO_SECURE_BYTES + i * LIUQIN_VIDEO_SECURE_PIECE;
    }
    return 0;
}
static inline bool liuqin_video_secure_give(uint32_t *taken, uint32_t address)
{
    const uint32_t first = LIUQIN_VIDEO_SECURE_END - LIUQIN_VIDEO_SECURE_BYTES;
    if (address < first || address >= LIUQIN_VIDEO_SECURE_END || (address - first) % LIUQIN_VIDEO_SECURE_PIECE) return false;
    const uint32_t bit = 1u << (address - first) / LIUQIN_VIDEO_SECURE_PIECE;
    if (!(*taken & bit)) return false;
    *taken &= ~bit;
    return true;
}
#endif
