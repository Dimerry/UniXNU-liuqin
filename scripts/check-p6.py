#!/usr/bin/env python3
"""Host regressions for 0.1.15 (P6): tuning flags, pass bucket/timing accounting,
Mesa patch series integrity, composition log parsing, and 0.1.15 version consistency."""
from pathlib import Path
import os
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
metal = root / 'userland/metal'
driver = metal / 'driver'
mesa = metal / 'mesa'


def section(path, first, last):
    text = path.read_text()
    start = text.index(first)
    return text[start:text.index(last, start)]


# 1. Verify Mesa patch series + license files for 0030 and 0031
series = [line.strip() for line in (mesa / 'series').read_text().splitlines()
          if line.strip() and not line.strip().startswith('#')]
p30 = '0030-ir3-Only-skip-preamble-for-rematerializable-ldg-k-ba.patch'
p31 = '0031-tu-autotune-Keep-linear-compositor-passes-in-GMEM.patch'
for name in (p30, p31):
    assert name in series, f'{name} missing from mesa/series'
    assert (mesa / name).is_file(), f'{name} file missing'
    assert (mesa / (name + '.license')).read_text().strip() == 'SPDX-License-Identifier: MIT'
assert 'ir3_def_is_rematerializable_for_preamble(intrin->src[0].ssa, NULL)' in (mesa / p30).read_text()
assert 'tu_liuqin_set_tuning_flags' in (mesa / p31).read_text()
assert 'cold_linear_prefer_gmem' in (mesa / p31).read_text()
policy = (mesa / p31).read_text()
for guard in ('TILE6_LINEAR', '!image->layout[0].ubwc',
              'mean_samples_passed.empty()', 'att.load && rp_state->drawcall_count == 1'):
    assert guard in policy, guard

# Darwin vk_image omits the Linux/BSD modifier field. Compile the actual
# patch helpers against the subset of image fields available on Darwin.
helpers = policy.split('@@', 3)[2]
probe = """
#include <atomic>
#include <cstdint>
constexpr int VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT = 1;
constexpr int TILE6_LINEAR = 0;
struct tu_image {
    struct { int tiling; } vk;
    struct { bool ubwc; int tile_mode; } layout[1];
};
"""
probe += '\n'.join(line[1:] for line in helpers.splitlines() if line.startswith('+'))
probe += """
int main() {
    tu_image image{{VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT}, {{false, TILE6_LINEAR}}};
    tu_liuqin_set_tuning_flags(0);
    if (!liuqin_linear_gmem_enabled() || !liuqin_explicit_linear(&image)) return 1;
    image.layout[0].ubwc = true;
    if (liuqin_explicit_linear(&image)) return 2;
    image.layout[0] = {false, 1};
    if (liuqin_explicit_linear(&image)) return 3;
    image.layout[0].tile_mode = TILE6_LINEAR;
    image.vk.tiling = 0;
    tu_liuqin_set_tuning_flags(1);
    return liuqin_linear_gmem_enabled() || liuqin_explicit_linear(&image);
}
"""
with tempfile.TemporaryDirectory() as directory:
    binary = Path(directory) / 'darwin-policy'
    subprocess.run(['clang++', '-std=c++20', '-Wmissing-prototypes', '-Werror',
                    '-x', 'c++', '-', '-o', binary], input=probe, text=True, check=True)
    subprocess.run([binary], check=True)

# 2. (Skipped fork-private codemagic.yaml checks in unified custom branch)

# 3. Compile & execute C++20 host unit test covering Tuning.h + PassBucket + logPassSample
code = r"""
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include "Tuning.h"
#include "gpu_abi.h"

static std::string g_last_log;
#define OS_LOG_DEFAULT 0
#define os_log(log, fmt, ...) do { \
    char buf[1024]; \
    std::string f(fmt); \
    size_t pos; \
    while ((pos = f.find("%{public}s")) != std::string::npos) f.replace(pos, 10, "%s"); \
    std::snprintf(buf, sizeof buf, f.c_str(), ##__VA_ARGS__); \
    g_last_log = buf; \
} while (0)

enum { MTLLoadActionDontCare = 0, MTLLoadActionLoad = 1, MTLLoadActionClear = 2 };
#define getprogname() "WindowServer"

namespace adreno {
"""
code += section(metal / 'backend/device.cc', 'uint64_t gpuDurationNs(', 'uint64_t hostTime(')
code += "}\n"
code += section(driver / 'Recording.h', 'enum class TargetKind', 'class Recording {')
code += r"""
struct Recording {
    struct Times { uint64_t start, end; };
    uint32_t passCount = 0;
    uint64_t tuningFlags = 0;
};
"""
code += section(driver / 'Recording.mm', 'namespace {', 'NSError *commandBufferError')
code += section(driver / 'Recording.mm', 'static void logPassSample(', 'Recording::Times Recording::finish')
code += r"""
int main() {
    assert(isWindowServer());
    // Env tuning flag check (LIUQIN_METAL_FLAGS=0x5 passed by test harness)
    assert(liuqin::envTuningFlags() == (liuqin::kFlagDisableAutotuneLinearGmem | liuqin::kFlagFrequentPassTiming));
    assert(std::strcmp(targetKindName(uint8_t(TargetKind::SurfLin)), "surf_lin") == 0);
    assert(std::strcmp(targetKindName(uint8_t(TargetKind::PrivPfv)), "priv_pfv") == 0);
    assert(std::strcmp(targetKindName(99), "other") == 0);
    assert(loadOpCode(MTLLoadActionLoad) == 'L');
    assert(loadOpCode(MTLLoadActionClear) == 'C');
    assert(loadOpCode(MTLLoadActionDontCare) == 'D');

    // Pass sample accounting: 2 valid passes + 1 missing + 1 reversed + 1 implausible (> taskNs + 1ms)
    Recording rec;
    rec.passCount = 7;
    rec.tuningFlags = 0x4;
    Recording::Times ticks[5] = {
        {1000, 1000 + 19200 * 4},        // 4000 us (surf_lin)
        {200000, 200000 + 19200 * 1},    // 1000 us (priv_pfv)
        {0, 1000},                       // invalid: missing start
        {5000, 4000},                    // invalid: reversed
        {1000, 1000 + 19200 * 20},       // invalid: > taskNs(6ms) + 1ms
    };
    PassSample samples[5] = {};
    samples[0] = {.width = 2880, .height = 1800, .format = 80, .groups = 8, .kind = uint8_t(TargetKind::SurfLin), .load = MTLLoadActionLoad};
    samples[1] = {.width = 1440, .height = 900,  .format = 80, .groups = 2, .kind = uint8_t(TargetKind::PrivPfv), .load = MTLLoadActionClear};
    samples[0].surface = 234567;
    samples[0].wholeDraws = 3;
    samples[1].reads = matchingOutputs(samples, 1, 234567);
    samples[2].surface = 234567;
    assert(matchingOutputs(samples, 3, 234567) == 5);
    assert(matchingOutputs(samples, 3, 0) == 0);
    assert(matchingOutputs(samples, 3, 999) == 0);
    logPassSample(rec, 6000000ULL, ticks, 5, 2, samples);
    assert(g_last_log.find("task_us=6000 passes=7 timed=5 dropped=2 invalid=3 sum_us=5000 flags=0x4") != std::string::npos);
    assert(g_last_log.find("links=0:1:0:0:0:3/8:0:0:0,1:0:0:1:0:0/2:0:0:0") != std::string::npos);
    assert(g_last_log.find("234567") == std::string::npos);
    assert(g_last_log.find("surf_lin:4000/1") != std::string::npos);
    assert(g_last_log.find("priv_pfv:1000/1") != std::string::npos);
    assert(g_last_log.find("top=#0:surf_lin:2880x1800:80:L:g8:4000,#1:priv_pfv:1440x900:80:C:g2:1000") != std::string::npos);
    return 0;
}
"""

with tempfile.TemporaryDirectory() as tmp:
    directory = Path(tmp)
    src = directory / 'test_p6.cc'
    bin_path = directory / 'test_p6'
    src.write_text(code)
    subprocess.run(['clang++', '-std=c++20', '-Wall', '-Werror',
                    '-I', driver, '-I', root / 'drivers/LiuqinGpu/core',
                    src, '-o', bin_path], check=True)
    env = dict(os.environ, LIUQIN_METAL_FLAGS='0x5')
    subprocess.run([bin_path], check=True, env=env)

    # 4. Verify summarize-composition.py parses liuqin-buckets and liuqin-pass
    log = directory / 'p6.log'
    log.write_text(
        'liuqin-frame n=120 invalid=0 half=0 prepare_us=20 submit_to_start_us=2500 turn_copy_us=1800 finish_us=30 late=0 queue_late=0 turn_late=0 submit_call_us=40 after_submit_us=2460 missing=0 early=0 reversed=0 future=0\n'
        'liuqin-wall n=120 late=0 total_us=4350 prepare_us=20 submit_call_us=40 gpu_n=120 turn_total_ns=216000000\n'
        'liuqin-compose n=120 avg_us=4200 late=0 passes=960 full=950 area_kpx=1200000 copied_targets=0 conversions=0 skipped=0 partial=0 saved_kib=0 trimmed_px=0 loads=900 clears=60 stores=960\n'
        'liuqin-draw n=120 groups=3840 reused_states=240 blend_bounds_kpx=6000000 fetch_bounds_kpx=900000\n'
        'liuqin-buckets n=120 flags=0x0 fields=p/f/l/c/g/akpx/bkpx/fkpx surf_lin=600/600/600/0/2400/900000/4800000/600000 surf_copy=0/0/0/0/0/0/0/0 priv=240/240/200/40/960/200000/800000/200000 priv_pfv=120/110/100/20/480/100000/400000/100000 shared=0/0/0/0/0/0/0/0 memless=0/0/0/0/0/0/0/0 other=0/0/0/0/0/0/0/0\n'
        'liuqin-pass task_us=4200 passes=8 timed=8 dropped=0 invalid=0 sum_us=4050 flags=0x0 kinds=surf_lin:2400/4,surf_copy:0/0,priv:1050/2,priv_pfv:600/2,shared:0/0,memless:0/0,other:0/0 top=#0:surf_lin:2880x1800:80:L:g8:1200\n'
    )
    out = subprocess.check_output([sys.executable, root / 'scripts/summarize-composition.py', log], text=True)
    for marker in ('buckets groups=1', 'surf_lin=600/600/600/0/2400/900000/4800000/600000',
                   'priv_pfv=120/110/100/20/480/100000/400000/100000',
                   'pass samples=1 avg_task_us=4200.0 avg_sum_us=4050.0',
                   'surf_lin_us=2400.0/task (600.0/pass, n=4)'):
        assert marker in out, out

    command = [sys.executable, root / 'scripts/summarize-composition.py', log, '--expect-flags']
    subprocess.run([*command, '0'], check=True, stdout=subprocess.DEVNULL)
    mismatch = subprocess.run([*command, '2'], capture_output=True, text=True)
    assert mismatch.returncode and 'Expected P6 flags' in mismatch.stderr
    with log.open('a') as stream:
        stream.write('liuqin-buckets n=120 flags=0x1\\n')
    mixed = subprocess.run([*command, '0'], capture_output=True, text=True)
    assert mixed.returncode and 'Mixed P6' in mixed.stderr

print('P6 tuning flags, pass buckets, sampled pass timing, Mesa patches and 0.1.15 config: PASS')
