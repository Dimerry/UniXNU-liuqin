#!/usr/bin/env python3
"""Host ASan/UBSan checks of package/GpuLlcc.h for SM8475 (liuqin) LLCC v2.1..v3.x and v4.1..v5.x."""
import os
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MAIN = r"""
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "GpuLlcc.h"

static unsigned checks;
static void check(bool ok, const char *what) {
    ++checks;
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", what);
        exit(1);
    }
}

enum { MAX_REGS = 256 };
typedef struct {
    uint32_t off;
    uint32_t val;
    bool used;
} RegSlot;

typedef struct {
    uint32_t version;
    uint32_t banks;
    bool v41;
    bool fail_bank2_cfg_write;
    bool fail_gbif_write;
    RegSlot bank[4][MAX_REGS];
    uint32_t gpu_cntl0;
    uint32_t gpu_cntl1;
    unsigned barriers;
    unsigned delays;
} MockHw;

static uint32_t *slot_ptr(RegSlot *arr, uint32_t off, bool create) {
    for (unsigned i = 0; i < MAX_REGS; ++i) {
        if (arr[i].used && arr[i].off == off) return &arr[i].val;
    }
    if (!create) return NULL;
    for (unsigned i = 0; i < MAX_REGS; ++i) {
        if (!arr[i].used) {
            arr[i].used = true;
            arr[i].off = off;
            arr[i].val = 0;
            return &arr[i].val;
        }
    }
    fprintf(stderr, "MockHw slot overflow\n");
    exit(2);
}

static int find_bank(uint64_t phys, uint32_t *off_out) {
    for (unsigned i = 0; i < SHENG_LLCC_BANKS; ++i) {
        if (phys >= sheng_llcc_bank_bases[i] && phys + 4 <= sheng_llcc_bank_bases[i] + SHENG_LLCC_WINDOW_SIZE) {
            *off_out = (uint32_t)(phys - sheng_llcc_bank_bases[i]);
            return (int)i;
        }
    }
    if (phys >= SHENG_LLCC_BROADCAST && phys + 4 <= (uint64_t)SHENG_LLCC_BROADCAST + SHENG_LLCC_WINDOW_SIZE) {
        *off_out = (uint32_t)(phys - SHENG_LLCC_BROADCAST);
        return 4;
    }
    return -1;
}

static int mock_llcc_rd(void *cookie, uint64_t phys, uint32_t *out) {
    MockHw *hw = (MockHw *)cookie;
    uint32_t off = 0;
    int b = find_bank(phys, &off);
    if (b < 0) return 1;
    if (off == SHENG_LLCC_COMMON_OFF) { *out = hw->version; return 0; }
    if (off == SHENG_LLCC_COMMON_OFF + 0xcu) { *out = hw->banks << 28; return 0; }
    if (b == 4) {
        uint32_t acc = 0;
        for (unsigned i = 0; i < 4; ++i) {
            uint32_t *p = slot_ptr(hw->bank[i], off, false);
            if (p) acc |= *p;
        }
        *out = acc;
        return 0;
    }
    uint32_t *p = slot_ptr(hw->bank[b], off, false);
    *out = p ? *p : 0u;
    return 0;
}

static int mock_llcc_wr(void *cookie, uint64_t phys, uint32_t val) {
    MockHw *hw = (MockHw *)cookie;
    uint32_t off = 0;
    int b = find_bank(phys, &off);
    if (b != 4) return 1;
    for (unsigned i = 0; i < 4; ++i) {
        if (hw->fail_bank2_cfg_write && i == 2 && off >= SHENG_LLCC_CFG_OFF) continue;
        *slot_ptr(hw->bank[i], off, true) = val;
        if (off < SHENG_LLCC_CFG_OFF && (off % SHENG_LLCC_ACT_STRIDE) == 0u && val == 2u) {
            uint32_t st_off = off + 4u;
            *slot_ptr(hw->bank[i], st_off, true) = hw->v41 ? 0x11u : 0x01u;
        }
        if (off < SHENG_LLCC_CFG_OFF && (off % SHENG_LLCC_ACT_STRIDE) == 8u && val == 1u) {
            uint32_t st_off = off - 4u;
            uint32_t *p = slot_ptr(hw->bank[i], st_off, true);
            *p &= ~0x10u;
        }
    }
    return 0;
}

static int mock_gpu_rd(void *cookie, uint32_t reg, uint32_t *out) {
    MockHw *hw = (MockHw *)cookie;
    if (reg == SHENG_A730_GBIF_SCACHE_CNTL0) { *out = hw->gpu_cntl0; return 0; }
    if (reg == SHENG_A730_GBIF_SCACHE_CNTL1) { *out = hw->gpu_cntl1; return 0; }
    return 1;
}

static int mock_gpu_wr(void *cookie, uint32_t reg, uint32_t val) {
    MockHw *hw = (MockHw *)cookie;
    if (hw->fail_gbif_write) return 0; /* simulate silent drop on readback */
    if (reg == SHENG_A730_GBIF_SCACHE_CNTL0) { hw->gpu_cntl0 = val; return 0; }
    if (reg == SHENG_A730_GBIF_SCACHE_CNTL1) { hw->gpu_cntl1 = val; return 0; }
    return 1;
}

static void mock_barrier(void *cookie) { ((MockHw *)cookie)->barriers++; }
static void mock_delay(void *cookie, unsigned us) { ((MockHw *)cookie)->delays += us; }

static void init_hw(MockHw *hw, uint32_t version, bool preprogrammed) {
    memset(hw, 0, sizeof(*hw));
    hw->version = version;
    hw->banks = 4u;
    hw->v41 = version >= SHENG_LLCC_VERSION_V41;
    for (unsigned i = 0; i < 4; ++i) {
        *slot_ptr(hw->bank[i], SHENG_LLCC_SLICE_CPUSS * SHENG_LLCC_ACT_STRIDE + 4u, true) = 2u;
        *slot_ptr(hw->bank[i], SHENG_LLCC_SLICE_GPU * SHENG_LLCC_ACT_STRIDE + 4u, true) = 2u;
        *slot_ptr(hw->bank[i], SHENG_LLCC_SLICE_GPUHTW * SHENG_LLCC_ACT_STRIDE + 4u, true) = 2u;
        if (hw->v41) {
            *slot_ptr(hw->bank[i], SHENG_LLCC_CFG_OFF + SHENG_LLCC_REG_VICT_PRIO, true) = UINT32_MAX;
        }
        if (preprogrammed) {
            /* Simulate XBL pre-programmed SCID 12 (2048 KiB) & SCID 11 (512 KiB) in deactivated state. */
            *slot_ptr(hw->bank[i], SHENG_LLCC_CFG_OFF + SHENG_LLCC_SLICE_GPU * 8u, true) = hw->v41 ? 0u : 0xffff0000u;
            *slot_ptr(hw->bank[i], SHENG_LLCC_CFG_OFF + 4u + SHENG_LLCC_SLICE_GPU * 8u, true) = 0x18000018u;
            *slot_ptr(hw->bank[i], SHENG_LLCC_CFG_OFF + SHENG_LLCC_SLICE_GPUHTW * 8u, true) = hw->v41 ? 0u : 0xffff0000u;
            *slot_ptr(hw->bank[i], SHENG_LLCC_CFG_OFF + 4u + SHENG_LLCC_SLICE_GPUHTW * 8u, true) = 0x08000018u;
            if (hw->v41) {
                *slot_ptr(hw->bank[i], SHENG_LLCC_CFG_OFF + 0x100u + SHENG_LLCC_SLICE_GPU * 4u, true) = 0xffffu;
                *slot_ptr(hw->bank[i], SHENG_LLCC_CFG_OFF + 0x100u + SHENG_LLCC_SLICE_GPUHTW * 4u, true) = 0xffffu;
            }
        }
    }
}

int main(void) {
    /* 1. Route encoding for SCID 12 (SM8475 LLCC_GPU) */
    check(sheng_gpu_llcc_gbif_route0(12u) == 0x3100u, "route0 for SCID 12");
    check(sheng_gpu_llcc_gbif_route1(12u) == 0x18c6318cu, "route1 for SCID 12");
    check(sheng_gpu_llcc_attr1(2048u, true) == 0x20000018u, "attr1 2048 KiB fixed_size priority=1");
    check(sheng_gpu_llcc_attr1(512u, true) == 0x08000018u, "attr1 512 KiB fixed_size priority=1");
    check(sheng_gpu_llcc_attr1(3072u, false) == 0x30000010u, "attr1 3072 KiB flexible priority=1 (CPUSS)");

    /* 2. LLCC v3.1 (SM8450/SM8475 < 4.1) empty banks full program + activate + GBIF + restart */
    MockHw hw;
    init_hw(&hw, 0x03010000u, false);
    ShengGpuLlccIo io = {&hw, mock_llcc_rd, mock_llcc_wr, mock_gpu_rd, mock_gpu_wr, mock_barrier, mock_delay};
    ShengGpuLlccSliceState gpu_s, htw_s;
    uint32_t reprograms = 0;
    volatile uint32_t tel[SHENG_LLCC_TEL_COUNT] = {0};
    sheng_gpu_llcc_configure(&io, 3u, &gpu_s, &htw_s, &reprograms, tel);
    check(gpu_s.stage == 4u && htw_s.stage == 3u && reprograms == 1u, "v3.1 empty banks full bringup");
    check(hw.gpu_cntl0 == 0x3100u && hw.gpu_cntl1 == 0x18c6318cu, "v3.1 GBIF programmed");
    uint32_t v = 0;
    mock_llcc_rd(&hw, sheng_llcc_bank_bases[3] + SHENG_LLCC_CFG_OFF + SHENG_LLCC_SLICE_GPU * 8u, &v);
    check(v == 0xffff0000u, "v3.1 ATTR0 encodes bonus_ways in bits 31:16");
    mock_llcc_rd(&hw, sheng_llcc_bank_bases[3] + SHENG_LLCC_CFG_OFF + SHENG_LLCC_REG_PCB_ACT, &v);
    check((v & ((1u << 12) | (1u << 11))) == ((1u << 12) | (1u << 11)), "v3.1 PCB_ACT retain_on_pc set for GPU+HTW");
    mock_llcc_rd(&hw, sheng_llcc_bank_bases[3] + SHENG_LLCC_CFG_OFF + SHENG_LLCC_REG_WRSC_EN, &v);
    check((v & (1u << 12)) != 0u && (v & (1u << 11)) == 0u && (v & (1u << 1)) == 0u, "v3.1 WRSC_EN set for GPU only");
    check(tel[SHENG_LLCC_TEL_RESERVED] == 0x321u, "v3.1 CPUSS SCID 1 activated 2>1 (stage 3)");
    /* Simulate GPU reset clearing GBIF */
    hw.gpu_cntl0 = 0; hw.gpu_cntl1 = 0;
    check(sheng_gpu_llcc_reprogram_on_restart(&io, true, &gpu_s, &htw_s, &reprograms, tel), "restart reprograms GBIF");
    check(hw.gpu_cntl0 == 0x3100u && hw.gpu_cntl1 == 0x18c6318cu && reprograms == 2u, "GBIF restored after reset");
    check(tel[SHENG_LLCC_TEL_RESERVED] == 0x321u, "restart preserves CPUSS telemetry");

    /* 2b. LLCC v3.1 with hardware PCB_ACT=0xffffffff (real SM8475 liuqin silicon default) */
    init_hw(&hw, 0x03010000u, false);
    for (unsigned i = 0; i < 4; ++i) {
        *slot_ptr(hw.bank[i], SHENG_LLCC_CFG_OFF + SHENG_LLCC_REG_PCB_ACT, true) = UINT32_MAX;
    }
    reprograms = 0;
    sheng_gpu_llcc_configure(&io, 3u, &gpu_s, &htw_s, &reprograms, tel);
    check(gpu_s.stage == 4u && htw_s.stage == 3u && reprograms == 1u, "v3.1 PCB_ACT=0xffffffff full bringup");
    check(hw.gpu_cntl0 == 0x3100u && hw.gpu_cntl1 == 0x18c6318cu, "v3.1 PCB_ACT=0xffffffff GBIF programmed");

    /* 3. LLCC v3.1 XBL-preprogrammed banks (accept existing table & activate without overwriting) */
    init_hw(&hw, 0x03010000u, true);
    reprograms = 0;
    sheng_gpu_llcc_configure(&io, 3u, &gpu_s, &htw_s, &reprograms, tel);
    check(gpu_s.stage == 4u && htw_s.stage == 3u && reprograms == 1u, "v3.1 XBL-preprogrammed activate");
    mock_llcc_rd(&hw, sheng_llcc_bank_bases[0] + SHENG_LLCC_CFG_OFF + 4u + SHENG_LLCC_SLICE_GPU * 8u, &v);
    check(v == 0x18000018u, "XBL ATTR1 preserved untouched");

    /* 4. LLCC v4.1 empty banks full bringup */
    init_hw(&hw, 0x04010000u, false);
    reprograms = 0;
    sheng_gpu_llcc_configure(&io, 3u, &gpu_s, &htw_s, &reprograms, tel);
    check(gpu_s.stage == 4u && htw_s.stage == 3u && reprograms == 1u, "v4.1 empty banks full bringup");
    mock_llcc_rd(&hw, sheng_llcc_bank_bases[2] + SHENG_LLCC_CFG_OFF + 0x100u + SHENG_LLCC_SLICE_GPU * 4u, &v);
    check(v == 0xffffu, "v4.1 ATTR2 bonus_ways written");

    /* 5. Failure rollback when bank 2 drops writes */
    init_hw(&hw, 0x03010000u, false);
    hw.fail_bank2_cfg_write = true;
    reprograms = 0;
    sheng_gpu_llcc_configure(&io, 3u, &gpu_s, &htw_s, &reprograms, tel);
    check(gpu_s.stage == 1u && htw_s.stage == 0u && reprograms == 0u, "failed bank write aborts cleanly");
    mock_llcc_rd(&hw, sheng_llcc_bank_bases[0] + SHENG_LLCC_CFG_OFF + 4u + SHENG_LLCC_SLICE_GPU * 8u, &v);
    check(v == 0u, "failed bank write rolls back bank 0 ATTR1");

    /* 5b. Each bit of gpu-llcc touches its own slice alone */
    init_hw(&hw, 0x03010000u, false);
    for (unsigned i = 0; i < SHENG_LLCC_TEL_COUNT; ++i) tel[i] = 0u;
    sheng_gpu_llcc_configure(&io, 1u, &gpu_s, &htw_s, &reprograms, tel);
    mock_llcc_rd(&hw, sheng_llcc_bank_bases[0] + SHENG_LLCC_CFG_OFF + 4u + SHENG_LLCC_SLICE_CPUSS * 8u, &v);
    check(gpu_s.stage == 4u && htw_s.stage == 3u && v == 0u && tel[SHENG_LLCC_TEL_RESERVED] == 0u, "gpu-llcc=1 leaves the processor's slice alone");
    init_hw(&hw, 0x03010000u, false);
    sheng_gpu_llcc_configure(&io, 2u, &gpu_s, &htw_s, &reprograms, tel);
    mock_llcc_rd(&hw, sheng_llcc_bank_bases[0] + SHENG_LLCC_CFG_OFF + 4u + SHENG_LLCC_SLICE_GPU * 8u, &v);
    check(gpu_s.stage == 0u && htw_s.stage == 0u && v == 0u && hw.gpu_cntl0 == 0u && tel[SHENG_LLCC_TEL_RESERVED] == 0x321u, "gpu-llcc=2 leaves the GPU's slices alone");

    /* 6. Disabled mode leaves hardware untouched */
    sheng_gpu_llcc_configure(&io, 0u, &gpu_s, &htw_s, &reprograms, tel);
    check(tel[SHENG_LLCC_TEL_ENABLED] == 0u && gpu_s.stage == 0u, "disabled telemetry zeroed");

    printf("PASS gpu llcc: %u checks\n", checks);
    return 0;
}
"""

def main():
    with tempfile.TemporaryDirectory(prefix='liuqin-gpu-llcc-') as work:
        c_src = Path(work, 'main.c')
        c_src.write_text(MAIN)
        cpp_src = Path(work, 'main.cpp')
        cpp_src.write_text('#include "GpuLlcc.h"\nint main() { return sheng_gpu_llcc_gbif_route0(12u) == 0x3100u ? 0 : 1; }\n')
        for compiler, flags, src in (
            (os.environ.get('CC', 'cc'), ['-std=c11', '-O1', '-fsanitize=address,undefined'], c_src),
            (os.environ.get('CXX', 'c++'), ['-std=c++17'], cpp_src),
        ):
            out = Path(work, src.stem + '_' + Path(compiler).name)
            subprocess.run([compiler, *flags, '-Wall', '-Wextra', '-Werror', '-I', str(ROOT / 'package'),
                            str(src), '-o', str(out)], check=True)
            subprocess.run([str(out)], check=True, env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'})

if __name__ == '__main__':
    main()
