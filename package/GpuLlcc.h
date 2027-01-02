/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SM8475 (Cape / Xiaomi Pad 6 Pro, liuqin) Adreno 730 GPU LLCC system-cache activation & GBIF routing helper.
 *
 * Verified against mainline Linux (master / v7.x):
 *   - arch/arm64/boot/dts/qcom/sm8450.dtsi (system-cache-controller@19200000:
 *     4 banks at 0x19200000, 0x19600000, 0x19300000, 0x19700000 [0x80000 each],
 *     broadcast at 0x19a00000 [0x80000])
 *   - drivers/soc/qcom/llcc-qcom.c (sm8450_data + sm8450_cfg + llcc_v2_1_reg_offset:
 *     COMMON_HW_INFO=0x34000, COMMON_STATUS0=0x3400c;
 *     SCID 12 LLCC_GPU    = 2048 KiB, priority=1, fixed_size=true, bonus_ways=0xffff,
 *                           retain_on_pc=true, write_scid_en=true, write_scid_cacheable_en=false;
 *     SCID 11 LLCC_GPUHTW =  512 KiB, priority=1, fixed_size=true, bonus_ways=0xffff,
 *                           retain_on_pc=true, write_scid_en=false, write_scid_cacheable_en=false;
 *     supports both LLCC v2.1..v3.x [< 0x04010000] and v4.1..v5.x [>= 0x04010000] layouts dynamically,
 *     and preserves consistent XBL-preprogrammed non-empty SCT entries while programming empty banks).
 *   - drivers/gpu/drm/msm/adreno/a6xx_gpu.c (a7xx_llc_activate:
 *     GBIF_SCACHE_CNTL1 [0x3c02] = scid * 0x02108421,
 *     GBIF_SCACHE_CNTL0 [0x3c01] = (scid << 10) | BIT(8);
 *     SCID 11 HTW slice activated without extra GBIF/SMMU write on QSMMUv500/MMU-500).
 *
 * From menglilongxia/xiaomi-pad-6pro-macos-turbo, which ran it on this tablet model, on the base of UniXNU's file for the SM8550.
 * Here the processor's slice has a bit of its own in gpu-llcc, so what each one brings can be measured alone.
 *
 * Pure freestanding C11/C++17 logic shared verbatim by PongAdrenoCp.cpp and host ASan/UBSan tests. */
#ifndef SHENG_GPU_LLCC_H
#define SHENG_GPU_LLCC_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __APPLE__
#define SHENG_LLCC_RO_CONST __attribute__((section("__DATA_CONST,__const")))
#else
#define SHENG_LLCC_RO_CONST
#endif

enum {
    SHENG_LLCC_MODE_GPU         = 1u,          /* gpu-llcc=1: the GPU's slice and its page walker's */
    SHENG_LLCC_MODE_CPU         = 2u,          /* gpu-llcc=2: the processor's slice; 3 is both */

    SHENG_LLCC_BANK0_BASE       = 0x19200000u,
    SHENG_LLCC_BANK1_BASE       = 0x19600000u,
    SHENG_LLCC_BANK2_BASE       = 0x19300000u,
    SHENG_LLCC_BANK3_BASE       = 0x19700000u,
    SHENG_LLCC_BROADCAST        = 0x19a00000u,
    SHENG_LLCC_WINDOW_SIZE      = 0x00080000u,
    SHENG_LLCC_BANKS            = 4u,
    SHENG_LLCC_COMMON_OFF       = 0x00034000u,
    SHENG_LLCC_CFG_OFF          = 0x00021000u,
    SHENG_LLCC_ACT_STRIDE       = 0x00001000u,
    SHENG_LLCC_VERSION_MIN      = 0x02010000u, /* LLCC_VERSION_2_1_0_0 (SM8450/SM8475 family) */
    SHENG_LLCC_VERSION_V41      = 0x04010000u, /* LLCC_VERSION_4_1_0_0 (separate ATTR2 + ALGO_CFG + ACT_COMPLETE) */
    SHENG_LLCC_VERSION_MAX_EXCL = 0x06000000u, /* LLCC_VERSION_6_0_0_0 uses v6 offsets */

    SHENG_LLCC_SLICE_CPUSS      = 1u,          /* sm8450_data: LLCC_CPUSS (3 MiB CPU system cache) */
    SHENG_LLCC_SLICE_GPU        = 12u,         /* sm8450_data: LLCC_GPU */
    SHENG_LLCC_SLICE_GPUHTW     = 11u,         /* sm8450_data: LLCC_GPUHTW */
    SHENG_LLCC_CPUSS_CAP_KIB    = 3072u,
    SHENG_LLCC_GPU_CAP_KIB      = 2048u,
    SHENG_LLCC_HTW_CAP_KIB      = 512u,
    SHENG_LLCC_BONUS_WAYS       = 0x0000ffffu,

    SHENG_LLCC_REG_DIS_CAP      = 0x00000f00u,
    SHENG_LLCC_REG_PCB_ACT      = 0x00000f04u,
    SHENG_LLCC_REG_WRSC_EN      = 0x00000f20u,
    SHENG_LLCC_REG_WRSC_CACH_EN = 0x00000f2cu,
    SHENG_LLCC_REG_VICT_PRIO    = 0x00000f30u,
    SHENG_LLCC_V21_BITMAP_COUNT = 4u,
    SHENG_LLCC_V41_BITMAP_COUNT = 11u,

    SHENG_A730_GBIF_SCACHE_CNTL0 = 0x00003c01u, /* dword offset in GPU register window */
    SHENG_A730_GBIF_SCACHE_CNTL1 = 0x00003c02u,
    SHENG_LLCC_ACT_POLL_US       = 100u,

    SHENG_LLCC_FAIL_SRC_BROADCAST = 4u,
    SHENG_LLCC_FAIL_SRC_GBIF      = 5u,

    SHENG_LLCC_TEL_ENABLED    = 0u,
    SHENG_LLCC_TEL_GPU_STAGE  = 1u,
    SHENG_LLCC_TEL_HTW_STAGE  = 2u,
    SHENG_LLCC_TEL_REPROGRAMS = 3u,
    SHENG_LLCC_TEL_VERSION    = 4u,
    SHENG_LLCC_TEL_BANKS      = 5u,
    SHENG_LLCC_TEL_GPU_BEFORE = 6u,
    SHENG_LLCC_TEL_GPU_AFTER  = 7u,
    SHENG_LLCC_TEL_HTW_BEFORE = 8u,
    SHENG_LLCC_TEL_HTW_AFTER  = 9u,
    SHENG_LLCC_TEL_ROUTE0     = 10u,
    SHENG_LLCC_TEL_ROUTE1     = 11u,
    SHENG_LLCC_TEL_FAIL_BANK  = 12u,
    SHENG_LLCC_TEL_FAIL_OFF   = 13u,
    SHENG_LLCC_TEL_FAIL_OBS   = 14u,
    SHENG_LLCC_TEL_RESERVED   = 15u,
    SHENG_LLCC_TEL_COUNT      = 16u
};

static const uint64_t sheng_llcc_bank_bases[SHENG_LLCC_BANKS] SHENG_LLCC_RO_CONST = {
    SHENG_LLCC_BANK0_BASE,
    SHENG_LLCC_BANK1_BASE,
    SHENG_LLCC_BANK2_BASE,
    SHENG_LLCC_BANK3_BASE
};

/* Per-SCID 32-bit bitmap register offsets within +0x21000 for LLCC v2.1..v3.x (< 4.1). */
static const uint32_t sheng_llcc_v21_bitmap_regs[SHENG_LLCC_V21_BITMAP_COUNT] SHENG_LLCC_RO_CONST = {
    SHENG_LLCC_REG_DIS_CAP,     /* LLCC_TRP_SCID_DIS_CAP_ALLOC */
    SHENG_LLCC_REG_PCB_ACT,     /* LLCC_TRP_PCB_ACT (retain_on_pc) */
    SHENG_LLCC_REG_WRSC_EN,     /* LLCC_TRP_WRSC_EN (write_scid_en) */
    SHENG_LLCC_REG_WRSC_CACH_EN /* LLCC_TRP_WRSC_CACHEABLE_EN (write_scid_cacheable_en) */
};

/* Per-SCID 32-bit bitmap register offsets within +0x21000 for LLCC v4.1..v5.x. */
static const uint32_t sheng_llcc_v41_bitmap_regs[SHENG_LLCC_V41_BITMAP_COUNT] SHENG_LLCC_RO_CONST = {
    0xf00u, /* LLCC_TRP_SCID_DIS_CAP_ALLOC */
    0xf0cu, /* LLCC_TRP_ALGO_CFG1 (stale_en) */
    0xf10u, /* LLCC_TRP_ALGO_CFG2 (stale_cap_en) */
    0xf14u, /* LLCC_TRP_ALGO_CFG3 (mru_uncap_en) */
    0xf18u, /* LLCC_TRP_ALGO_CFG4 (mru_rollover) */
    0xf1cu, /* LLCC_TRP_ALGO_CFG5 (alloc_oneway_en) */
    0xf20u, /* LLCC_TRP_WRSC_EN (write_scid_en) */
    0xf24u, /* LLCC_TRP_ALGO_CFG6 (ovcap_en) */
    0xf28u, /* LLCC_TRP_ALGO_CFG7 (ovcap_prio) */
    0xf30u, /* LLCC_TRP_ALGO_CFG8 (vict_prio) */
    0xf2cu  /* LLCC_TRP_WRSC_CACHEABLE_EN (write_scid_cacheable_en) */
};

typedef struct {
    unsigned stage;
    uint32_t version;
    uint32_t banks;
    uint32_t config;
    uint32_t ways;
    uint32_t before;
    uint32_t after;
    uint32_t route[2];
    uint32_t bank;
    uint32_t observed;
    uint32_t offset;
} ShengGpuLlccSliceState;

/* Hardware I/O callbacks for LLCC physical MMIO and GPU dword register space.
 * All read/write callbacks return 0 on success, non-zero on error/unmapped. */
typedef struct {
    void *cookie;
    int (*llcc_read32)(void *cookie, uint64_t phys, uint32_t *out);
    int (*llcc_write32)(void *cookie, uint64_t phys, uint32_t value);
    int (*gpu_read32)(void *cookie, uint32_t reg_dword, uint32_t *out);
    int (*gpu_write32)(void *cookie, uint32_t reg_dword, uint32_t value);
    void (*barrier)(void *cookie);
    void (*delay_us)(void *cookie, unsigned us);
} ShengGpuLlccIo;

static inline bool sheng_gpu_llcc_version_supported(uint32_t version, uint32_t banks)
{
    return version != UINT32_MAX &&
           version >= SHENG_LLCC_VERSION_MIN &&
           version < SHENG_LLCC_VERSION_MAX_EXCL &&
           banks == SHENG_LLCC_BANKS;
}

static inline bool sheng_gpu_llcc_is_v41(uint32_t version)
{
    return version >= SHENG_LLCC_VERSION_V41;
}

static inline uint32_t sheng_gpu_llcc_attr1(unsigned capacity_kib, bool fixed_size)
{
    const uint32_t lines_per_bank = (capacity_kib * 1024u) / SHENG_LLCC_BANKS / 64u;
    return (lines_per_bank << 16) | (1u << 4) | (fixed_size ? (1u << 3) : 0u);
}

static inline uint32_t sheng_gpu_llcc_attr0(uint32_t version)
{
    return sheng_gpu_llcc_is_v41(version) ? 0u : ((uint32_t)SHENG_LLCC_BONUS_WAYS << 16);
}

static inline uint32_t sheng_gpu_llcc_gbif_route0(unsigned slice_id)
{
    return ((slice_id & 0x1fu) << 10) | (1u << 8);
}

static inline uint32_t sheng_gpu_llcc_gbif_route1(unsigned slice_id)
{
    return (slice_id & 0x1fu) * 0x02108421u;
}

static inline uint32_t sheng_llcc_bitmap_want_cfg(uint32_t reg_off, uint32_t original, unsigned slice_id, bool write_scid_en)
{
    const uint32_t bit = 1u << (slice_id & 31u);
    if (reg_off == SHENG_LLCC_REG_PCB_ACT)
        return original | bit;
    if (write_scid_en && reg_off == SHENG_LLCC_REG_WRSC_EN)
        return original | bit;
    return original & ~bit;
}

static inline uint32_t sheng_gpu_llcc_bitmap_want(uint32_t reg_off, uint32_t original, unsigned slice_id, bool is_htw)
{
    return sheng_llcc_bitmap_want_cfg(reg_off, original, slice_id, !is_htw);
}

static inline void sheng_llcc_activate_slice_cfg(
    const ShengGpuLlccIo *io,
    ShengGpuLlccSliceState *s,
    unsigned slice_id,
    unsigned cap_kib,
    bool fixed_size,
    bool write_scid_en)
{
    if (!io || !s || !io->llcc_read32 || !io->llcc_write32 || !io->barrier || !io->delay_us)
        return;
    const uint32_t attr1 = sheng_gpu_llcc_attr1(cap_kib, fixed_size);
    s->stage = 1u;
    s->bank = 0u;
    s->offset = SHENG_LLCC_COMMON_OFF;
    s->observed = 0u;

    uint32_t status0 = 0u;
    if (io->llcc_read32(io->cookie, sheng_llcc_bank_bases[0] + SHENG_LLCC_COMMON_OFF, &s->version) ||
        io->llcc_read32(io->cookie, sheng_llcc_bank_bases[0] + SHENG_LLCC_COMMON_OFF + 0xcu, &status0)) {
        s->observed = UINT32_MAX;
        return;
    }
    s->banks = status0 >> 28;
    if (!sheng_gpu_llcc_version_supported(s->version, s->banks)) {
        s->observed = s->version;
        return;
    }

    const bool v41 = sheng_gpu_llcc_is_v41(s->version);
    const uint32_t attr0 = sheng_gpu_llcc_attr0(s->version);
    const uint32_t *bitmap_regs = v41 ? sheng_llcc_v41_bitmap_regs : sheng_llcc_v21_bitmap_regs;
    const unsigned bitmap_count = v41 ? SHENG_LLCC_V41_BITMAP_COUNT : SHENG_LLCC_V21_BITMAP_COUNT;

    bool active = true;
    unsigned empty_banks = 0u;
    uint32_t first_attr0 = 0u, first_attr1 = 0u, first_attr2 = 0u;
    uint32_t original[SHENG_LLCC_V41_BITMAP_COUNT];
    uint32_t wanted[SHENG_LLCC_V41_BITMAP_COUNT];
    for (unsigned j = 0u; j < SHENG_LLCC_V41_BITMAP_COUNT; ++j) {
        original[j] = 0u;
        wanted[j] = 0u;
    }

    for (unsigned i = 0u; i < SHENG_LLCC_BANKS; ++i) {
        const uint64_t bank_base = sheng_llcc_bank_bases[i];
        const uint64_t cfg_base = bank_base + SHENG_LLCC_CFG_OFF;
        const uint64_t act_base = bank_base + (uint64_t)slice_id * SHENG_LLCC_ACT_STRIDE;
        s->bank = i;

        uint32_t obs_attr0 = 0u, obs_attr1 = 0u, obs_attr2 = 0u, st = 0u;
        s->offset = slice_id * 8u;
        if (io->llcc_read32(io->cookie, cfg_base + slice_id * 8u, &obs_attr0) ||
            io->llcc_read32(io->cookie, cfg_base + 4u + slice_id * 8u, &obs_attr1) ||
            (v41 && io->llcc_read32(io->cookie, cfg_base + 0x100u + slice_id * 4u, &obs_attr2)) ||
            io->llcc_read32(io->cookie, act_base + 4u, &st)) {
            s->observed = UINT32_MAX;
            return;
        }
        s->config = obs_attr1;
        s->ways = v41 ? obs_attr2 : (obs_attr0 >> 16);
        s->before = st;

        /* Require hardware status in known active (1) or deactivated (2) state (rejects dead 0/0xffffffff bus). */
        if ((st & 3u) != 1u && (st & 3u) != 2u) {
            s->offset = slice_id * SHENG_LLCC_ACT_STRIDE + 4u;
            s->observed = st;
            return;
        }

        const bool empty = (obs_attr0 == 0u && obs_attr1 == 0u && (!v41 || obs_attr2 == 0u) && (st & 3u) == 2u);
        if (empty) {
            ++empty_banks;
        } else {
            /* XBL/TZ may pre-program SCT slices across all 4 banks. Accept any consistent non-empty bank config
             * (attr1 != 0 and identical across all 4 banks) without overwriting XBL's programming. */
            if (obs_attr1 == 0u || obs_attr1 == UINT32_MAX || obs_attr0 == UINT32_MAX ||
                (v41 && obs_attr2 == UINT32_MAX)) {
                s->offset = 4u + slice_id * 8u;
                s->observed = obs_attr1;
                return;
            }
            if (i == 0u) {
                first_attr0 = obs_attr0;
                first_attr1 = obs_attr1;
                first_attr2 = obs_attr2;
            } else if (obs_attr0 != first_attr0 || obs_attr1 != first_attr1 || (v41 && obs_attr2 != first_attr2)) {
                s->offset = (obs_attr1 != first_attr1) ? (4u + slice_id * 8u) : (slice_id * 8u);
                s->observed = (obs_attr1 != first_attr1) ? obs_attr1 : obs_attr0;
                return;
            }
        }

        for (unsigned j = 0u; j < bitmap_count; ++j) {
            const uint32_t reg = bitmap_regs[j];
            s->offset = reg;
            if (io->llcc_read32(io->cookie, cfg_base + reg, &s->observed)) {
                s->observed = UINT32_MAX;
                return;
            }
            if (empty) {
                if ((s->observed == UINT32_MAX &&
                     reg != SHENG_LLCC_REG_VICT_PRIO &&
                     reg != SHENG_LLCC_REG_PCB_ACT) ||
                    (i > 0u && original[j] != s->observed)) {
                    return;
                }
                original[j] = s->observed;
                wanted[j] = sheng_llcc_bitmap_want_cfg(reg, s->observed, slice_id, write_scid_en);
            }
        }
        active = active && ((st & 3u) == 1u);
    }

    if (empty_banks != 0u) {
        if (empty_banks != SHENG_LLCC_BANKS) {
            s->bank = SHENG_LLCC_FAIL_SRC_BROADCAST;
            s->offset = 4u + slice_id * 8u;
            s->observed = empty_banks;
            return;
        }
        const uint64_t bcast_cfg = (uint64_t)SHENG_LLCC_BROADCAST + SHENG_LLCC_CFG_OFF;
        s->bank = SHENG_LLCC_FAIL_SRC_BROADCAST;
        for (unsigned j = 0u; j < bitmap_count; ++j) {
            const uint32_t reg = bitmap_regs[j];
            s->offset = reg;
            if (io->llcc_read32(io->cookie, bcast_cfg + reg, &s->observed) || s->observed != original[j])
                return;
        }

        bool wrote_ok = !io->llcc_write32(io->cookie, bcast_cfg + 4u + slice_id * 8u, attr1) &&
                        !io->llcc_write32(io->cookie, bcast_cfg + slice_id * 8u, attr0) &&
                        (!v41 || !io->llcc_write32(io->cookie, bcast_cfg + 0x100u + slice_id * 4u, SHENG_LLCC_BONUS_WAYS));
        for (unsigned j = 0u; wrote_ok && j < bitmap_count; ++j) {
            if (original[j] != wanted[j])
                wrote_ok = !io->llcc_write32(io->cookie, bcast_cfg + bitmap_regs[j], wanted[j]);
        }
        io->barrier(io->cookie);

        bool verified = wrote_ok;
        for (unsigned i = 0u; verified && i < SHENG_LLCC_BANKS; ++i) {
            const uint64_t cfg_base = sheng_llcc_bank_bases[i] + SHENG_LLCC_CFG_OFF;
            uint32_t obs0 = 0u, obs1 = 0u, obs2 = 0u;
            s->bank = i;
            if (io->llcc_read32(io->cookie, cfg_base + slice_id * 8u, &obs0) ||
                io->llcc_read32(io->cookie, cfg_base + 4u + slice_id * 8u, &obs1) ||
                (v41 && io->llcc_read32(io->cookie, cfg_base + 0x100u + slice_id * 4u, &obs2))) {
                verified = false;
                s->offset = 4u + slice_id * 8u;
                s->observed = UINT32_MAX;
                break;
            }
            s->config = obs1;
            s->ways = v41 ? obs2 : (obs0 >> 16);
            if (obs0 != attr0 || obs1 != attr1 || (v41 && obs2 != SHENG_LLCC_BONUS_WAYS)) {
                verified = false;
                s->offset = (obs1 != attr1) ? (4u + slice_id * 8u) : ((obs0 != attr0) ? (slice_id * 8u) : (0x100u + slice_id * 4u));
                s->observed = (obs1 != attr1) ? obs1 : ((obs0 != attr0) ? obs0 : obs2);
                break;
            }
            for (unsigned j = 0u; j < bitmap_count; ++j) {
                const uint32_t reg = bitmap_regs[j];
                s->offset = reg;
                if (io->llcc_read32(io->cookie, cfg_base + reg, &s->observed) || s->observed != wanted[j]) {
                    verified = false;
                    break;
                }
            }
        }

        if (!verified) {
            for (unsigned j = 0u; j < bitmap_count; ++j) {
                if (original[j] != wanted[j])
                    (void)io->llcc_write32(io->cookie, bcast_cfg + bitmap_regs[j], original[j]);
            }
            if (v41)
                (void)io->llcc_write32(io->cookie, bcast_cfg + 0x100u + slice_id * 4u, 0u);
            (void)io->llcc_write32(io->cookie, bcast_cfg + slice_id * 8u, 0u);
            (void)io->llcc_write32(io->cookie, bcast_cfg + 4u + slice_id * 8u, 0u);
            io->barrier(io->cookie);
            return;
        }
    }

    s->stage = 2u;
    if (!active) {
        const uint64_t bcast_act = (uint64_t)SHENG_LLCC_BROADCAST + (uint64_t)slice_id * SHENG_LLCC_ACT_STRIDE;
        s->bank = SHENG_LLCC_FAIL_SRC_BROADCAST;
        s->offset = slice_id * SHENG_LLCC_ACT_STRIDE;
        if (io->llcc_write32(io->cookie, bcast_act + 0u, 3u)) return;
        io->barrier(io->cookie);
        if (io->llcc_write32(io->cookie, bcast_act + 0u, 2u)) return;
        io->barrier(io->cookie);

        const uint32_t poll_mask = v41 ? 0x13u : 0x03u;
        const uint32_t poll_want = v41 ? 0x11u : 0x01u;
        for (unsigned us = 0u; us < SHENG_LLCC_ACT_POLL_US; ++us) {
            bool all_active = true;
            for (unsigned i = 0u; i < SHENG_LLCC_BANKS; ++i) {
                const uint64_t act_base = sheng_llcc_bank_bases[i] + (uint64_t)slice_id * SHENG_LLCC_ACT_STRIDE;
                uint32_t st = 0u;
                if (io->llcc_read32(io->cookie, act_base + 4u, &st)) {
                    s->bank = i;
                    s->offset = slice_id * SHENG_LLCC_ACT_STRIDE + 4u;
                    s->observed = UINT32_MAX;
                    return;
                }
                s->after = st;
                if ((st & poll_mask) != poll_want) {
                    all_active = false;
                    s->bank = i;
                    s->offset = slice_id * SHENG_LLCC_ACT_STRIDE + 4u;
                    s->observed = st;
                }
            }
            if (all_active) {
                active = true;
                break;
            }
            io->delay_us(io->cookie, 1u);
        }
        if (!active) return;
        if (v41) {
            (void)io->llcc_write32(io->cookie, bcast_act + 8u, 1u);
            io->barrier(io->cookie);
        }
    } else {
        s->after = s->before;
    }

    s->bank = 0u;
    s->offset = 0u;
    s->observed = 0u;
    s->stage = 3u;
}

static inline void sheng_gpu_llcc_activate_slice(
    const ShengGpuLlccIo *io,
    ShengGpuLlccSliceState *s,
    unsigned slice_id,
    bool is_htw)
{
    const unsigned cap_kib = is_htw ? SHENG_LLCC_HTW_CAP_KIB : SHENG_LLCC_GPU_CAP_KIB;
    /* sm8450_data sets fixed_size = true for both LLCC_GPU (12) and LLCC_GPUHTW (11). */
    sheng_llcc_activate_slice_cfg(io, s, slice_id, cap_kib, true, !is_htw);
}

static inline uint32_t sheng_llcc_pack_cpuss_tel(const ShengGpuLlccSliceState *cpuss_s)
{
    if (!cpuss_s) return 0u;
    return (((uint32_t)cpuss_s->stage & 0xfu) << 8) |
           ((cpuss_s->before & 0xfu) << 4) |
           (cpuss_s->after & 0xfu);
}

static inline bool sheng_gpu_llcc_program_gbif(
    const ShengGpuLlccIo *io,
    ShengGpuLlccSliceState *gpu_state)
{
    if (!io || !gpu_state || !io->gpu_read32 || !io->gpu_write32 || !io->barrier)
        return false;
    const uint32_t route0 = sheng_gpu_llcc_gbif_route0(SHENG_LLCC_SLICE_GPU);
    const uint32_t route1 = sheng_gpu_llcc_gbif_route1(SHENG_LLCC_SLICE_GPU);
    uint32_t prev0 = 0u, prev1 = 0u;
    gpu_state->bank = SHENG_LLCC_FAIL_SRC_GBIF;
    gpu_state->offset = SHENG_A730_GBIF_SCACHE_CNTL0;
    if (io->gpu_read32(io->cookie, SHENG_A730_GBIF_SCACHE_CNTL0, &prev0) ||
        io->gpu_read32(io->cookie, SHENG_A730_GBIF_SCACHE_CNTL1, &prev1) ||
        prev0 == UINT32_MAX || prev1 == UINT32_MAX) {
        gpu_state->observed = (prev0 == UINT32_MAX) ? prev0 : prev1;
        return false;
    }

    bool ok = !io->gpu_write32(io->cookie, SHENG_A730_GBIF_SCACHE_CNTL1, route1) &&
              !io->gpu_write32(io->cookie, SHENG_A730_GBIF_SCACHE_CNTL0, route0);
    io->barrier(io->cookie);
    if (ok) {
        ok = !io->gpu_read32(io->cookie, SHENG_A730_GBIF_SCACHE_CNTL0, &gpu_state->route[0]) &&
             !io->gpu_read32(io->cookie, SHENG_A730_GBIF_SCACHE_CNTL1, &gpu_state->route[1]) &&
             gpu_state->route[0] == route0 && gpu_state->route[1] == route1;
    }
    if (!ok) {
        gpu_state->offset = (gpu_state->route[0] != route0) ? SHENG_A730_GBIF_SCACHE_CNTL0 : SHENG_A730_GBIF_SCACHE_CNTL1;
        gpu_state->observed = (gpu_state->route[0] != route0) ? gpu_state->route[0] : gpu_state->route[1];
        (void)io->gpu_write32(io->cookie, SHENG_A730_GBIF_SCACHE_CNTL0, prev0);
        (void)io->gpu_write32(io->cookie, SHENG_A730_GBIF_SCACHE_CNTL1, prev1);
        io->barrier(io->cookie);
        return false;
    }
    gpu_state->bank = 0u;
    gpu_state->offset = 0u;
    gpu_state->observed = 0u;
    gpu_state->stage = 4u;
    return true;
}

static inline void sheng_gpu_llcc_publish_telemetry(
    volatile uint32_t *tel,
    bool enabled,
    const ShengGpuLlccSliceState *gpu_s,
    const ShengGpuLlccSliceState *htw_s,
    uint32_t reprograms)
{
    if (!tel) return;
    tel[SHENG_LLCC_TEL_ENABLED]    = enabled ? 1u : 0u;
    tel[SHENG_LLCC_TEL_GPU_STAGE]  = gpu_s ? (uint32_t)gpu_s->stage : 0u;
    tel[SHENG_LLCC_TEL_HTW_STAGE]  = htw_s ? (uint32_t)htw_s->stage : 0u;
    tel[SHENG_LLCC_TEL_REPROGRAMS] = reprograms;
    tel[SHENG_LLCC_TEL_VERSION]    = gpu_s ? gpu_s->version : 0u;
    tel[SHENG_LLCC_TEL_BANKS]      = gpu_s ? gpu_s->banks : 0u;
    tel[SHENG_LLCC_TEL_GPU_BEFORE] = gpu_s ? gpu_s->before : 0u;
    tel[SHENG_LLCC_TEL_GPU_AFTER]  = gpu_s ? gpu_s->after : 0u;
    tel[SHENG_LLCC_TEL_HTW_BEFORE] = htw_s ? htw_s->before : 0u;
    tel[SHENG_LLCC_TEL_HTW_AFTER]  = htw_s ? htw_s->after : 0u;
    tel[SHENG_LLCC_TEL_ROUTE0]     = gpu_s ? gpu_s->route[0] : 0u;
    tel[SHENG_LLCC_TEL_ROUTE1]     = gpu_s ? gpu_s->route[1] : 0u;
    if (gpu_s && gpu_s->stage < 4u) {
        tel[SHENG_LLCC_TEL_FAIL_BANK] = gpu_s->bank;
        tel[SHENG_LLCC_TEL_FAIL_OFF]  = gpu_s->offset;
        tel[SHENG_LLCC_TEL_FAIL_OBS]  = gpu_s->observed;
    } else if (htw_s && htw_s->stage < 3u) {
        tel[SHENG_LLCC_TEL_FAIL_BANK] = htw_s->bank;
        tel[SHENG_LLCC_TEL_FAIL_OFF]  = htw_s->offset;
        tel[SHENG_LLCC_TEL_FAIL_OBS]  = htw_s->observed;
    } else {
        tel[SHENG_LLCC_TEL_FAIL_BANK] = 0u;
        tel[SHENG_LLCC_TEL_FAIL_OFF]  = 0u;
        tel[SHENG_LLCC_TEL_FAIL_OBS]  = 0u;
    }
    if (!enabled)
        tel[SHENG_LLCC_TEL_RESERVED] = 0u;
}

static inline void sheng_gpu_llcc_configure(
    const ShengGpuLlccIo *io,
    unsigned mode,
    ShengGpuLlccSliceState *gpu_s,
    ShengGpuLlccSliceState *htw_s,
    uint32_t *reprograms,
    volatile uint32_t *tel)
{
    if (!gpu_s || !htw_s) return;
    if (!(mode & (SHENG_LLCC_MODE_GPU | SHENG_LLCC_MODE_CPU))) {
        const ShengGpuLlccSliceState zero = {0u, 0u, 0u, 0u, 0u, 0u, 0u, {0u, 0u}, 0u, 0u, 0u};
        *gpu_s = zero;
        *htw_s = zero;
        if (reprograms) *reprograms = 0u;
        sheng_gpu_llcc_publish_telemetry(tel, false, gpu_s, htw_s, 0u);
        return;
    }
    const ShengGpuLlccSliceState zero = {0u, 0u, 0u, 0u, 0u, 0u, 0u, {0u, 0u}, 0u, 0u, 0u};
    *gpu_s = zero;
    *htw_s = zero;
    ShengGpuLlccSliceState cpuss_s = zero;
    if (mode & SHENG_LLCC_MODE_GPU)
        sheng_gpu_llcc_activate_slice(io, gpu_s, SHENG_LLCC_SLICE_GPU, false);
    if (gpu_s->stage == 3u && sheng_gpu_llcc_program_gbif(io, gpu_s)) {
        if (reprograms) ++(*reprograms);
        sheng_gpu_llcc_activate_slice(io, htw_s, SHENG_LLCC_SLICE_GPUHTW, true);
    }
    /* Ensure SM8475 CPUSS 3 MiB system cache slice (SCID 1, sm8450_data activate_on_init=true) is active;
     * preserves XBL's SCT entry if pre-programmed and never interferes with GPU slices. */
    if (mode & SHENG_LLCC_MODE_CPU)
        sheng_llcc_activate_slice_cfg(io, &cpuss_s, SHENG_LLCC_SLICE_CPUSS, SHENG_LLCC_CPUSS_CAP_KIB, false, false);
    sheng_gpu_llcc_publish_telemetry(tel, true, gpu_s, htw_s, reprograms ? *reprograms : 0u);
    if (tel) tel[SHENG_LLCC_TEL_RESERVED] = sheng_llcc_pack_cpuss_tel(&cpuss_s);
}

/* Fast restart helper after GPU RBBM_SW_RESET_CMD: LLCC slices remain active in SoC SRAM,
 * while GPU-side GBIF_SCACHE_CNTL0/1 must be re-programmed once GX/GBIF comes out of reset. */
static inline bool sheng_gpu_llcc_reprogram_on_restart(
    const ShengGpuLlccIo *io,
    bool enabled,
    ShengGpuLlccSliceState *gpu_s,
    const ShengGpuLlccSliceState *htw_s,
    uint32_t *reprograms,
    volatile uint32_t *tel)
{
    if (!enabled || !gpu_s || gpu_s->stage != 4u) return false;
    const bool ok = sheng_gpu_llcc_program_gbif(io, gpu_s);
    if (ok && reprograms) ++(*reprograms);
    else if (!ok) gpu_s->stage = 3u;
    sheng_gpu_llcc_publish_telemetry(tel, true, gpu_s, htw_s, reprograms ? *reprograms : 0u);
    return ok;
}

#endif /* SHENG_GPU_LLCC_H */
