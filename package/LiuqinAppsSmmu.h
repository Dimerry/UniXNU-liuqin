/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* A translating domain on the firmware-managed apps SMMU (0x15000000) for masters with several stream IDs: a free context bank, an
 * ASID no enabled bank uses and one free stream-match slot per SID, chosen by the rules Sm8550QupDma.c applies on this board, and the
 * stream routes to the bank once the caller has programmed and enabled it (ArmSmmu4KProgramDisabledContext). Page tables are the
 * caller's (ArmSmmu4KLive). The caller holds sm8550_apps_smmu_lock from the pick through the route, and the master stays idle. */
#ifndef LIUQIN_APPS_SMMU_H
#define LIUQIN_APPS_SMMU_H
#include <stdbool.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
#define LIUQIN_APPS_SMMU_BASE 0x15000000ULL
/* sm8450.dtsi apps_smmu: the implemented global and context-bank registers; liuqin's other drivers map 0xd0000. */
#define LIUQIN_APPS_SMMU_SIZE 0x000d0000ULL
#define LIUQIN_APPS_SMMU_MAX_STREAMS 8u
/* sm8450.dtsi iris iommus: <&apps_smmu 0x2180 0x400>, <&apps_smmu 0x2187 0x400>; the second cell is SMR_MASK. */
#define LIUQIN_APPS_SMMU_SID_MASK 0x0400u

struct liuqin_apps_smmu_io {
    void *context;
    uint32_t (*read)(void *context, uint32_t offset);
    void (*write)(void *context, uint32_t offset, uint32_t value);   /* completes the store */
};
struct liuqin_apps_smmu_domain {
    unsigned bank, asid, pages, count;
    unsigned slots[LIUQIN_APPS_SMMU_MAX_STREAMS];
    uint16_t sids[LIUQIN_APPS_SMMU_MAX_STREAMS];
    uint32_t id0, id1, id2;
    /* exhausted: 1 stream slots, 2 context banks, 3 ASIDs */
    unsigned free_slots, unused_banks, exhausted;
    bool routed;
};
/* Chooses the bank, ASID and slots. Errno-style: -EINVAL arguments, -ENOTSUP an SMMU this does not drive, -EBUSY a SID already routed,
 * -ENOSPC nothing free. Nothing is written. */
int liuqin_apps_smmu_pick(const struct liuqin_apps_smmu_io *, const uint16_t *sids, unsigned count, struct liuqin_apps_smmu_domain *);
/* Routes every SID to the bank (S2CR before SMR, each read back); on a mismatch the slots written so far fault again. */
int liuqin_apps_smmu_route(const struct liuqin_apps_smmu_io *, struct liuqin_apps_smmu_domain *);
/* The SIDs fault again and their slots are free (S2CR fault type, SMR invalid). The bank is the caller's to disable. */
void liuqin_apps_smmu_unroute(const struct liuqin_apps_smmu_io *, struct liuqin_apps_smmu_domain *);
#ifdef __cplusplus
}
#endif
#endif
