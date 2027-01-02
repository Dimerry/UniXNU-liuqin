#!/usr/bin/env python3
"""Host ASan/UBSan and wiring checks for the display on a dock (USB-C DisplayPort), from UniXNU-sheng's script of this name.

liuqin has no PS5169, no display standby and no DPU 9.0; its sideband switch sits on the USB repeater's bus and its vertical sync is polled."""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PACKAGE = ROOT / 'kits/sheng' if (ROOT / 'kits/sheng').is_dir() else ROOT / 'package'

with tempfile.TemporaryDirectory(prefix='sheng-dp-host-') as tmp:
    tmp_path = Path(tmp)
    for compiler, extra_flags, name in (
        ('cc', ['-std=c11'], 'sheng-dp-core-c'),
        ('c++', ['-x', 'c++', '-std=c++17'], 'sheng-dp-core-cxx'),
    ):
        exe = tmp_path / name
        build = subprocess.run(
            [compiler, *extra_flags, '-Wall', '-Wextra', '-Werror', '-O1', '-g',
             '-fsanitize=address,undefined', str(PACKAGE / 'tests/sheng_dp_core_host.c'),
             '-o', str(exe)],
            capture_output=True, text=True)
        if build.returncode != 0:
            sys.stderr.write(build.stderr)
            raise SystemExit(f'FAIL: sheng dp host tests ({compiler} build)')
        res = subprocess.run([str(exe)], capture_output=True, text=True)
        sys.stderr.write(res.stderr)
        if res.returncode != 0:
            raise SystemExit(f'FAIL: sheng dp host tests ({compiler} run)')
        print(f'{compiler}: {res.stdout.strip()}')

# Verify Phase 1 & Phase 2 wiring and safety invariants across board files.
dp_src = (PACKAGE / 'ShengDp.cpp').read_text()
for marker in (
    'PE_parse_boot_argn("dp"',
    'SHENG_DP_RO_CONST',
    'SHENG_GCC_USB3_COM_AUX_OFF',
    'SHENG_DP_MMIO_BASE',
    'SHENG_DISPCC_DPTX0_AUX_CBCR',
    'SHENG_DISPCC_DPTX0_LINK_CBCR',
    'SHENG_DISPCC_DPTX0_PIXEL0_CBCR',
    'SHENG_DP_HBR2_SCRAM_RESET',
    '0x00002000u',
    'SHENG_QMP_DP_PHY_PD_CTL',
    'SHENG_DP_P0_TPG_MAIN_CTRL',
    'kLiuqinDpSerdesHbr2',
    'kShengDpSwingHbrRbr',
    'dpTrainAt',
    'dpProgramStream',
    'wr32(ahb, SHENG_DP_INTR_STATUS, 0u)',
    'wr32(aux, SHENG_DP_HPD_INT_MASK, 0u)',
    'qcom_i2c5_xfer',
    'qcom_dp_phy_power',
    'qcom_qmp_set_dp_mode',
    'sheng_dp_altmode_start',
    'sheng_dp_altmode_receive',
):
    if marker not in dp_src:
        raise SystemExit(f'FAIL: ShengDp.cpp missing {marker!r}')

qmp_tbl = (PACKAGE / 'ShengQmpDpTables.h').read_text()
for marker in ('kShengQmpV6DpSerdes', 'kShengDpSwingHbrRbr', 'kShengDpSwingHbr23', '__DATA_CONST,__const'):
    if marker not in qmp_tbl:
        raise SystemExit(f'FAIL: ShengQmpDpTables.h missing {marker!r}')
liuqin_tbl = (PACKAGE / 'LiuqinQmpDpTables.h').read_text()
for marker in ('kLiuqinDpSerdesRbr', 'kLiuqinDpSerdesHbr', 'kLiuqinDpSerdesHbr2', 'kLiuqinDpSerdesHbr3', 'GPL-2.0-only'):
    if marker not in liuqin_tbl:
        raise SystemExit(f'FAIL: LiuqinQmpDpTables.h missing {marker!r}')

bat_src = (PACKAGE / 'ShengBattery.cpp').read_text()
for marker in ('sheng_dp_altmode_start', 'sheng_dp_altmode_receive', '32780u', 'sheng_dp_is_active'):
    if marker not in bat_src:
        raise SystemExit(f'FAIL: ShengBattery.cpp missing {marker!r}')

sleep_src = (PACKAGE / 'LiuqinSleep.cpp').read_text()
for marker in ('sheng_dp_sleep_quiesce();', 'sheng_dp_sleep_wake();'):
    if marker not in sleep_src:
        raise SystemExit(f'FAIL: LiuqinSleep.cpp missing {marker!r}')
if sleep_src.index('sheng_battery_sleep(1);') > sleep_src.index('sheng_dp_sleep_quiesce();'):
    raise SystemExit('FAIL: LiuqinSleep.cpp must give up fast charging before anything else, the display included')

# The battery service's work loop watches the charge current, so a notification must never make it wait for the link's worker.
receive = dp_src[dp_src.index('uint32_t sheng_dp_altmode_receive('):]
receive = receive[:receive.index('\n}\n')]
if 'IOLockLock' in receive or 'IOSleep' in receive:
    raise SystemExit('FAIL: sheng_dp_altmode_receive() must not wait: it runs on the work loop that watches the charge current')

ldp_src = (PACKAGE / 'LegacyDisplayProbe.cpp').read_text()
for marker in ('sheng_dp_probe', 'sheng_external_display_static_init', 'sheng_ext_display_attach', 'dispext0'):
    if marker not in ldp_src:
        raise SystemExit(f'FAIL: LegacyDisplayProbe.cpp missing {marker!r}')

# Verify Phase 3 DPU 8.1, INTF_0's frames, ShengExternalDisplay, and SMMU 8-slot invariants.
for marker in (
    'SHENG_DPU_CTL1',
    'SHENG_DPU_DMA2',
    'SHENG_DPU_CTL_EXT2_LM4',
    'dpPipelineFreeLocked',
    'SHENG_DPU_INTF0',
    'SHENG_DPU_MERGE3D2',
    'sheng_dp_dpu_plan_mode',
    'sheng_dp_dpu_start',
    'sheng_dp_dpu_flip',
    'sheng_dp_dpu_flip_ubwc',
    'sheng_dp_dpu_stop',
    'sheng_dp_compute_sspp_frame',
    'dpDpuResetUbwcPipe',
    'dpDpuObserveUbwcErrors',
    'native_dpu_ubwc_ready',
    'native_dpu_ubwc_hbb',
    'sheng_dp_dpu_is_active',
    'sheng_dp_is_active',
    'sheng_dp_sleep_quiesce',
    'sheng_dp_sleep_wake',
    'sheng_dp_sink_ready_for_display',
    'sheng_ext_underrun_count',
    '0x00000011u',
    'dpQuiesceLinkLocked',
    'wr32(p0, SHENG_DP_P0_TIMING_ENG_EN, 0u)',
    'wr32(m, SHENG_DPU_MERGE3D2 + 0x004u, 0u)',
    'sheng_dp_hotplug_owner',
    'sheng_dp_hotplug_token',
    'sheng_dp_hotplug_current',
    'sheng_dp_clear_hotplug_cb',
    'dbg ctl1=%x/%x/%x/%x i0=%x/%x',
):
    if marker not in dp_src:
        raise SystemExit(f'FAIL: ShengDp.cpp missing Phase 3 {marker!r}')
stop_fn = dp_src[dp_src.index('bool dpDpuStopLocked('):dp_src.index('bool dpQuiesceLinkLocked(ShengDpState *st, bool keepAux) {')]
for stop_marker in (
    'SHENG_DPU_CTL1 + 0x030u',
    'SHENG_DPU_CTL1 + 0x01cu',
    'SHENG_DPU_CTL1 + 0x128u',
    'SHENG_DPU_FLUSH_PERIPH',
    'dispccEnablePixelClk(',
):
    if stop_marker not in stop_fn:
        raise SystemExit(f'FAIL: dpDpuStopLocked() missing {stop_marker!r}')
phy_aux_fn = dp_src[dp_src.index('bool phyAuxInit('):dp_src.index('void phyCalibrateAux(')]
if 'dpQuiesceLinkLocked(st, true)' not in phy_aux_fn:
    raise SystemExit('FAIL: phyAuxInit() must quiesce active link/pixel clocks before DP_PHY_CTRL SW_RESET_PLL')
if phy_aux_fn.index('dpQuiesceLinkLocked(st, true)') > phy_aux_fn.index('SHENG_DP_PHY_CTRL, 0x5u'):
    raise SystemExit('FAIL: phyAuxInit() must call dpQuiesceLinkLocked() BEFORE SHENG_DP_PHY_CTRL SW_RESET_PLL')
if '+ 0x700u' in dp_src:
    raise SystemExit('FAIL: ShengDp.cpp must NOT write SM8650 UCSC +0x700u on SM8475 DPU 8.1 (SSPP len=0x32c)')
if '0x01000011u' in dp_src or '(1u << 23)' in dp_src:
    raise SystemExit('FAIL: ShengDp.cpp must NOT write non-Linux INTF_CONFIG bit 23 or INTF_CONFIG2 bit 24')

vblank_src = (PACKAGE / 'LiuqinExtVblank.cpp').read_text()
for marker in ('sheng_ext_vblank_register', 'sheng_ext_vblank_frame', 'sheng_ext_vblank_enable', 'sheng_ext_vblank_count',
               'sheng_ext_underrun_count'):
    if marker not in vblank_src:
        raise SystemExit(f'FAIL: LiuqinExtVblank.cpp missing {marker!r}')

ext_src = (PACKAGE / 'ShengExternalDisplay.cpp').read_text()
for marker in (
    'kExtSmmuSlotBase = 4',
    'kExtScratchSlot  = 7',
    'kExtMaxPages     = 8192',
    'colorRemapMode = 0',
    'isMainDisplay() override { return false; }',
    'native_legacy_relbufinfo_notify_dispatch',
    'native_legacy_hotplug_notify',
    'sheng_dp_hotplug_token',
    'sheng_dp_hotplug_current',
    'sheng_dp_set_hotplug_cb_ex',
    'sheng_dp_clear_hotplug_cb',
    'tryStopDpuAndReleaseSlots',
    'directSlotMatchesUbwc',
    'extCleanDcachePoC',
    'sheng_external_display_allocate',
    'native_legacy_ioav_color(2, 8, 0, 0, 0, 1,',
    'extBackgroundOnlyState',
    'native_legacy_surface_bounds_bpp',
    'sheng_display_standby_wait_awake',
    'sheng_system_sleeping',
    'dispClockReady',
    'native_dpu_ubwc_ready',
    'native_dpu_set_scanout_slot',
    'native_dpu_retain_ubwc_companion',
    'native_dpu_ubwc_companion_matches',
    'sheng_dp_ubwc_covers',
    'sheng_dp_dpu_flip_ubwc',
    'takePlainBuffers',
    'sheng_dp_smmu_untranslated',
):
    if marker not in ext_src:
        raise SystemExit(f'FAIL: ShengExternalDisplay.cpp missing {marker!r}')
board_toml = (ROOT / 'board.toml').read_text()
if re.findall(r'^\s*"(dp=[^"]*)"', board_toml, re.M) != ['dp=3']:
    raise SystemExit('FAIL: board.toml does not publish the external display')
# Querying timing during a flip cannot clear either timer. Clearing twice
# releases the family request once, while the hardware flip remains pinned.
latch = ext_src[ext_src.index('    void checkLatchComplete()'):ext_src.index('    void finishTransfer(')]
queue = ext_src[ext_src.index('    void resetSwapQueue('):ext_src.index('    IOReturn collectCompletionReports(')]
hooks = r'''
#include <cassert>
#include <cstdint>
#define NATIVE_LEGACY_CLEAR_SWAP_QUEUE 1
struct Timer {
    unsigned cancels=0, arms=0;
    void cancelTimeout() { ++cancels; }
    void setTimeoutUS(unsigned) { ++arms; }
};
struct OriginalLegacySwapRequest {};
struct IOMobileFramebufferLegacy {
    unsigned clears=0;
    virtual bool are_timings_enabled() const=0;
    virtual void clear_up_swap_queue_gated() { ++clears; }
};
struct Test : IOMobileFramebufferLegacy {
    bool pendingDpuStop=false, connected=true, transferred=true, detachedLatch=false, fenceCaptured=true;
    bool pending=true;
    int shownSlot=0, pendingSlot=1;
    unsigned fenceTarget=1, fenceSince=1, latchFrameCount=20, count=20, kicks=0;
    uint64_t latchStart=0;
    Timer fence, latch;
    Timer *fenceTimer=&fence, *latchTimer=&latch;
    OriginalLegacySwapRequest request;
    const OriginalLegacySwapRequest *latchRequest=&request, *fenceFor=&request;
    uint64_t mach_absolute_time() { return 1000; }
    void absolutetime_to_nanoseconds(uint64_t n, uint64_t *out) { *out=n; }
    bool sheng_dp_dpu_flush_pending() { return pending; }
    uint32_t sheng_dp_dpu_frame_count() { return count; }
    void clearValidated() {}
    void kickSwapQueue() { ++kicks; }
    void withdrawFromGpu() {}
    void finishTransfer(const OriginalLegacySwapRequest *) { assert(false); }
''' + latch + queue + r'''
};
int main() {
    Test t;
    assert(!t.are_timings_enabled() && t.latchRequest && !t.fence.cancels && !t.latch.cancels);
    t.clear_up_swap_queue_gated();
    t.clear_up_swap_queue_gated();
    assert(t.clears==2 && t.detachedLatch && !t.latchRequest && !t.fenceFor);
    assert(t.fence.cancels==2 && !t.latch.cancels && t.shownSlot==0 && t.pendingSlot==1);
    t.checkLatchComplete();
    t.pending=false;
    t.checkLatchComplete();
    assert(t.latch.arms==2 && !t.kicks && t.pendingSlot==1);
    ++t.count;
    t.checkLatchComplete();
    t.checkLatchComplete();
    assert(!t.detachedLatch && t.shownSlot==1 && t.pendingSlot==-1 && t.kicks==1);
}
'''
with tempfile.TemporaryDirectory(prefix='sheng-dp-queue-') as tmp:
    exe = Path(tmp) / 'queue'
    subprocess.run(['c++', '-x', 'c++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                    '-fsanitize=address,undefined', '-', '-o', exe], input=hooks, text=True, check=True)
    subprocess.run([exe], check=True)
    print('PASS external timing query and repeated cancellation with an outstanding CTL_1 flush')

if 'native_legacy_ioav_color(2, 8, 0, 0, 0, 16,' in ext_src:
    raise SystemExit('FAIL: ShengExternalDisplay.cpp must NOT use Colorimetry=16 (triggers b3a8/mtlFmt=550 crash on external display)')

bld_src = (ROOT / 'scripts/build-liuqin-gop-display-27.py').read_text()
for marker in ('ShengExternalDisplay.cpp', '__ZTV20ShengExternalDisplay', '__GLOBAL__sub_I_ShengExternalDisplay.cpp', "'ShengDp'",
               "'LiuqinExtVblank'"):
    if marker not in bld_src:
        raise SystemExit(f'FAIL: build-liuqin-gop-display-27.py missing {marker!r}')

# Compile the display's declarations against the actual UFS window when available.
# Standalone device checks still validate the external allocation without submodules.
slot_check = '#include <stdint.h>\n#include <stddef.h>\n'
for name in ('kExtSmmuSlotBase', 'kExtDirectSlots', 'kExtScratchSlot', 'kExtMaxPages'):
    declaration = re.search(rf'^constexpr unsigned {name}\s*=\s*[^;]+;', ext_src, re.M)
    if not declaration:
        raise SystemExit(f'FAIL: missing external display constant {name}')
    slot_check += declaration.group() + '\n'
slot_check += '''
static_assert(kExtSmmuSlotBase == 4 && kExtDirectSlots == 3);
static_assert(kExtScratchSlot == kExtSmmuSlotBase + kExtDirectSlots);
static_assert(kExtMaxPages == 8192);
'''
ufs = ROOT / 'drivers/ShengUfs'
includes = ['-I', str(ufs)]
if (ufs / 'NativeUfs.cpp').is_file():
    slot_check += '''
#include "SmmuTakeover.h"
static_assert(kDpuSmmuSlots > kDpuSmmuWritebackSlot && kDpuSmmuWritebackSlot == 12);
static_assert(kExtScratchSlot < kDpuSmmuWritebackSlot);
static_assert(kExtMaxPages <= kDpuSmmuSlotPages);
'''
    for gop in (ROOT / 'drivers/GopFramebuffer', ROOT.parent / 'GopFramebuffer',
                ROOT.parent / 'UniXNU/drivers/GopFramebuffer'):
        if (gop / 'NativeDpuBackend.h').is_file():
            includes += ['-I', str(gop)]
            slot_check += '''
#include "NativeDpuBackend.h"
constexpr unsigned dpSlots = ((1u << (kExtDirectSlots + 1)) - 1) << kExtSmmuSlotBase;
static_assert((native_dpu::kDefaultSlotMaskMultiDpSafe & dpSlots) == 0);
static_assert(native_dpu::kMaxDirectSlots <= kDpuSmmuWritebackSlot);
static_assert(native_dpu::kMaxSlotPages <= kDpuSmmuSlotPages);
'''
            break
subprocess.run(['c++', '-std=c++17', '-fsyntax-only', '-x', 'c++', *includes, '-'],
               input=slot_check, text=True, check=True)

bde_src = (PACKAGE / 'BootDiagExport.c').read_text()
for marker in ('unixnu_dp_status', 'unixnu_dp_ctrl', 'd_dp_status[] BDE_DC', 'd_dp_ctrl[] BDE_DC'):
    if marker not in bde_src:
        raise SystemExit(f'FAIL: BootDiagExport.c missing {marker!r}')

dwc3_path = ROOT / 'drivers/QcomDwc3/QcomDwc3.cpp'
if dwc3_path.is_file():
    dwc3_src = dwc3_path.read_text()
    for marker in ('qcom_i2c5_xfer', 'qcom_dp_phy_power', 'qcom_qmp_set_dp_mode', 'gI2cLock', 'gBroughtUp'):
        if marker not in dwc3_src:
            raise SystemExit(f'FAIL: QcomDwc3.cpp missing {marker!r}')

def extract_brace_block(src, signature):
    start = src.index(signature)
    opening = src.index('{', start)
    depth, end = 1, opening + 1
    while depth:
        depth += (src[end] == '{') - (src[end] == '}')
        end += 1
    return src[start:end]

# Exercise real ShengExternalDisplay stop-pin (B1) and UBWC slot-matching/selection (M7/M8) methods.
with tempfile.TemporaryDirectory() as tmp:
    t = Path(tmp)
    ext_inc = '\n\n'.join([
        extract_brace_block(ext_src, 'void releaseDirectSlots()'),
        extract_brace_block(ext_src, 'bool tryStopDpuAndReleaseSlots()'),
        extract_brace_block(ext_src, 'bool directSlotMatchesUbwc('),
        extract_brace_block(ext_src, 'int mapDirectSlot('),
    ])
    (t / 'ext_methods.inc').write_text(ext_inc + '\n')
    ext_cpp = t / 'ext_slot_stop_host.cpp'
    ext_cpp.write_text(r'''#include <cassert>
#include <cstdint>
#include <cstdio>
#include "ShengDpCore.h"

using addr64_t = uint64_t;
using IOByteCount = uint64_t;
using IOReturn = int;
constexpr IOReturn kIOReturnSuccess = 0;
constexpr unsigned kIOMemoryMapperNone = 0;
constexpr unsigned kExtDirectSlots = 3;
constexpr unsigned kExtSmmuSlotBase = 4;
constexpr unsigned kExtMaxPages = 8192;

struct OSObject {
    int refs = 1;
    void retain() { ++refs; }
    void release() { assert(refs > 0); --refs; }
};
struct IOMemoryDescriptor : OSObject {
    uint64_t pa = 0;
    uint64_t len = 4096;
    int prepares = 0;
    IOReturn prepare() { ++prepares; return kIOReturnSuccess; }
    void complete() { assert(prepares > 0); --prepares; }
    IOByteCount getLength() const { return len; }
    addr64_t getPhysicalSegment(IOByteCount off, IOByteCount *outLen, unsigned) const {
        if (off >= len) { if (outLen) *outLen = 0; return 0; }
        if (outLen) *outLen = len - off;
        return pa + off;
    }
};
#define OSSafeReleaseNULL(p) do { if (p) { (p)->release(); (p) = nullptr; } } while (0)
struct IOTimerEventSource {
    unsigned cancels = 0, timeouts = 0, lastMs = 0;
    void cancelTimeout() { ++cancels; }
    void setTimeoutMS(unsigned ms) { ++timeouts; lastMs = ms; }
};

static volatile uint32_t native_ufs_dpu_state = 0x80000000u;
static uint32_t gSlotMapped[8];
static uint64_t gSlotAnchor[8];
static unsigned gUnmaps = 0;
static bool gStopSucceeds = true;
static IOMemoryDescriptor *gRegComp = nullptr;
static bool gRegReady = false;
static uint32_t gRegTotal = 0, gRegOff = 0, gRegPitch = 0, gRegFlag = 0;

static uint32_t native_ufs_dpu_map(unsigned slot, const uint64_t *pages, unsigned count) {
    assert(slot < 8);
    if (!pages || !count) {
        if (gSlotMapped[slot]) ++gUnmaps;
        gSlotMapped[slot] = 0u;
        return 1u;
    }
    gSlotMapped[slot] = 0x40000000u + slot * 0x04000000u;
    return gSlotMapped[slot];
}
static void native_dpu_set_scanout_slot(unsigned slot, uint64_t pa) {
    assert(slot < 8);
    gSlotAnchor[slot] = pa;
}
static bool sheng_dp_dpu_stop(void) { return gStopSucceeds; }
static bool native_dpu_ubwc_ready(void) { return true; }
static bool native_dpu_retain_ubwc_companion(uint64_t, IOMemoryDescriptor **out_comp,
                                             uint32_t *tot, uint32_t *off, uint32_t *pitch, uint32_t *flag) {
    if (!gRegReady || !out_comp) return false;
    *out_comp = gRegComp;
    if (gRegComp) { gRegComp->retain(); gRegComp->prepare(); }
    if (tot) *tot = gRegTotal;
    if (off) *off = gRegOff;
    if (pitch) *pitch = gRegPitch;
    if (flag) *flag = gRegFlag;
    return true;
}
static bool native_dpu_query_ubwc_surface(uint64_t, uint32_t *tot, uint32_t *off, uint32_t *pitch, uint32_t *flag) {
    if (!gRegReady) return false;
    if (tot) *tot = gRegTotal;
    if (off) *off = gRegOff;
    if (pitch) *pitch = gRegPitch;
    if (flag) *flag = gRegFlag;
    return true;
}
static bool native_dpu_ubwc_companion_matches(uint64_t, const IOMemoryDescriptor *comp_desc, bool cur_active) {
    return (gRegReady == cur_active) && (!gRegReady || gRegComp == comp_desc);
}

struct ExtHarness {
    struct DirectSlot {
        OSObject *surface;
        IOMemoryDescriptor *memory;
        IOMemoryDescriptor *compMemory;
        uint32_t iova;
        uint64_t used;
        uint64_t anchorPhysical;
        ShengDpUbwc ubwc;
    };
    DirectSlot directSlots[kExtDirectSlots]{};
    uint64_t pageListBuf[kExtMaxPages]{};
    uint64_t *pageList = pageListBuf;
    uint64_t directClock = 0;
    int shownSlot = -1;
    int pendingSlot = -1;
    uint32_t activeWidth = 1920u;
    uint32_t activeHeight = 1080u;
    bool pendingDpuStop = false, detachedLatch = true;
    IOTimerEventSource timer{};
    IOTimerEventSource *stopRetryTimer = &timer;
#include "ext_methods.inc"
};

int main() {
    ExtHarness h{};
    OSObject surf{};
    IOMemoryDescriptor linMem{}; linMem.pa = 0x80000000ull; linMem.len = 1920u * 1080u * 4u;
    const uint32_t off1 = 0x10000u, pitch1 = 1920u * 4u, flag1 = 192u, tot1 = off1 + pitch1 * 1088u;
    IOMemoryDescriptor compA{}; compA.pa = 0x90000000ull; compA.len = tot1;
    IOMemoryDescriptor compB{}; compB.pa = 0x92000000ull; compB.len = tot1;

    // 1. Map surface with UBWC companion A into a direct slot, mark it as shownSlot.
    gRegReady = true; gRegComp = &compA; gRegTotal = tot1; gRegOff = off1; gRegPitch = pitch1; gRegFlag = flag1;
    const int s0 = h.mapDirectSlot(&surf, &linMem);
    assert(s0 >= 0 && s0 < int(kExtDirectSlots));
    assert(h.directSlots[s0].compMemory == &compA && gSlotMapped[kExtSmmuSlotBase + s0] != 0u);
    h.shownSlot = s0;

    // 2. Replace companion A with companion B while s0 is live (shownSlot).
    //    mapDirectSlot() MUST NOT return stale s0; it must keep s0 pinned and map B into another slot!
    gRegComp = &compB;
    const int s1 = h.mapDirectSlot(&surf, &linMem);
    assert(s1 >= 0 && s1 != s0 && h.directSlots[s0].compMemory == &compA && h.directSlots[s1].compMemory == &compB);
    assert(gSlotMapped[kExtSmmuSlotBase + s0] != 0u && gSlotMapped[kExtSmmuSlotBase + s1] != 0u);
    assert(compA.refs == 2 && compB.refs == 2);

    // 3. Same descriptor compB with changed layout metadata must fail directSlotMatchesUbwc() and remap!
    h.shownSlot = s1; // s1 live with old layout; s0 is now retired!
    gRegOff = off1 + 0x4000u; gRegTotal = gRegOff + pitch1 * 1088u; compB.len = gRegTotal;
    assert(!h.directSlotMatchesUbwc(h.directSlots[s1]));
    const int s2 = h.mapDirectSlot(&surf, &linMem);
    assert(s2 >= 0 && s2 != s1 && h.directSlots[s2].ubwc.pixel_offset == gRegOff);
    assert(h.directSlots[s1].compMemory == &compB); // live stale slot s1 kept pinned

    // 4. Failed sheng_dp_dpu_stop() MUST NOT unmap or release direct slots and MUST arm retry timer.
    gStopSucceeds = false;
    const unsigned unmapsBefore = gUnmaps;
    assert(!h.tryStopDpuAndReleaseSlots());
    assert(h.pendingDpuStop && h.detachedLatch && h.timer.timeouts == 1u && h.timer.lastMs == 100u);
    assert(gUnmaps == unmapsBefore && h.directSlots[s1].surface == &surf && gSlotMapped[kExtSmmuSlotBase + s1] != 0u);

    // 5. Once stop succeeds, tryStopDpuAndReleaseSlots() cancels retry and cleanly releases all slots.
    gStopSucceeds = true;
    assert(h.tryStopDpuAndReleaseSlots());
    assert(!h.pendingDpuStop && !h.detachedLatch && h.timer.cancels == 1u && h.shownSlot == -1 && h.pendingSlot == -1);
    assert(gSlotMapped[4] == 0u && gSlotMapped[5] == 0u && gSlotMapped[6] == 0u);
    assert(surf.refs == 1 && linMem.refs == 1 && linMem.prepares == 0);
    assert(compA.refs == 1 && compA.prepares == 0 && compB.refs == 1 && compB.prepares == 0);

    std::printf("PASS: ShengExternalDisplay stop-pin and UBWC slot match/selection host test\n");
    return 0;
}
''')
    ext_exe = t / 'ext_slot_stop_host'
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror',
                    '-Wno-address',
                    '-O1', '-g', '-fsanitize=address,undefined',
                    '-I', str(PACKAGE), '-I', str(t), str(ext_cpp), '-o', str(ext_exe)], check=True)
    print(subprocess.run([str(ext_exe)], check=True, capture_output=True, text=True).stdout.strip())

# The two buffers of the untranslated way: only when the stream is known to be untranslated, in memory that board.toml keeps back whole,
# and never the one shown.
with tempfile.TemporaryDirectory() as tmp:
    t = Path(tmp)
    (t / 'plain.inc').write_text('\n\n'.join(extract_brace_block(ext_src, signature) for signature in (
        'static bool translated()', 'bool plainKeeps()', 'void takePlainBuffers()', 'void turnPlain()')))
    values = {name: int(re.search(rf'^constexpr uint32_t {name} = (0x[0-9A-Fa-f]+)u;', ext_src, re.M)[1], 16) for name in ('kExtPlainBase', 'kExtPlainEach')}
    kept = [tuple(int(part, 16) for part in item) for item in
            re.findall(r'"(0x[0-9A-Fa-f]+):(0x[0-9A-Fa-f]+)"', re.search(r'"owned_memory_outside_reserved" = \[(.*?)\]', (ROOT / 'board.toml').read_text(), re.S)[1])]
    assert any(base <= values['kExtPlainBase'] and values['kExtPlainBase'] + 2 * values['kExtPlainEach'] <= base + size for base, size in kept), \
        'board.toml does not keep the external display\'s buffers back'
    # With 8 GB the kernel has nothing below 4 GiB, and none of what the table does name there may lie in the buffers.
    low8 = [(int(a, 16), int(n, 16)) for a, n in re.findall(r'\{"[^"]+",\s*(0x[0-9A-Fa-f]+),\s*(0x[0-9A-Fa-f]+),\s*AddMem',
                                                          (ROOT / 'variants/8gb/MemoryMapLib.c').read_text())]
    assert low8 and not any(base < values['kExtPlainBase'] + 2 * values['kExtPlainEach'] and values['kExtPlainBase'] < base + size for base, size in low8), \
        'the 8 GB memory map uses the external display\'s buffers'
    ensure = extract_brace_block(ext_src, 'bool ensureScratch(')
    first = ensure[:ensure.index('        if (!&native_ufs_dpu_map')] + '        return false;\n    }\n'
    (t / 'ensure.inc').write_text(first)
    (t / 'plain_host.cpp').write_text(r"""#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <unistd.h>
#include "ShengDpCore.h"
using ppnum_t = uint32_t;
constexpr uint64_t PAGE_SIZE = 16384;
constexpr unsigned kIOMapAnywhere = 1, kIOMapWriteCombineCache = 0x400;
#define atop(a) ((a) / PAGE_SIZE)
#define bzero(p, n) memset(p, 0, n)
#define __asm__
#define volatile(...)
static void IOLog(const char *, ...) {}
static uint64_t gKeptFrom = kBase, gKeptTo = kBase + 2ull * kEach;
static bool gLow = true, gMapFails, gNoMemory;
static int gAlive;
static int pmap_valid_page(ppnum_t p) {const uint64_t a = p * PAGE_SIZE; return gLow && !(a >= gKeptFrom && a < gKeptTo);}
struct IOMemoryMap {
    uint64_t len; void *bytes; bool mapped;
    uint64_t getVirtualAddress() {return reinterpret_cast<uint64_t>(bytes);}
    uint64_t getLength() {return len;}
    void release() {--gAlive; if (mapped) munmap(bytes, len); else free(bytes); delete this;}
};
struct IODeviceMemory {
    uint64_t len;
    static IODeviceMemory *withRange(uint64_t at, uint64_t n) {assert(at == kBase && n == 2ull * kEach); ++gAlive; return new IODeviceMemory{n};}
    IOMemoryMap *map(unsigned how) {
        assert(how == (kIOMapAnywhere | kIOMapWriteCombineCache));
        if (gMapFails) return nullptr;
        ++gAlive;
        // No memory: every MiB is the same one, so that only the last word written stays.
        void *bytes = nullptr;
        if (gNoMemory) {
            FILE *one = tmpfile();
            assert(one && !ftruncate(fileno(one), 0x100000));
            bytes = mmap(nullptr, len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            for (uint64_t i = 0; i < len; i += 0x100000)
                assert(mmap(static_cast<char *>(bytes) + i, 0x100000, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fileno(one), 0) != MAP_FAILED);
            fclose(one);
        }
        auto *m = new IOMemoryMap{len, bytes ? bytes : malloc(len), bytes != nullptr};
        memset(m->bytes, 0xa5, len);
        return m;
    }
    void release() {--gAlive; delete this;}
};
#define OSSafeReleaseNULL(p) do { if (p) { (p)->release(); (p) = nullptr; } } while (0)
static uint32_t native_ufs_dpu_map(unsigned, const uint64_t *, unsigned) {return 0;}
static uint32_t native_ufs_dpu_state, native_ufs_dpu_smmu[24];
constexpr uint32_t kExtPlainBase = kBase, kExtPlainEach = kEach;
struct Display {
    IOMemoryMap *plainMap = nullptr;
    void *scratchVa = nullptr;
    uint32_t plainBytes = 0, scratchIova = 0, scratchBytes = 0, scratchStride = 0, scratchW = 0, scratchH = 0;
#include "plain.inc"
#include "ensure.inc"
    ~Display() {OSSafeReleaseNULL(plainMap);}
};
static void stream(uint32_t s2cr, uint32_t cbar, uint32_t sctlr) {
    memset(native_ufs_dpu_smmu, 0, sizeof native_ufs_dpu_smmu);
    native_ufs_dpu_smmu[0] = 0x80000000u; native_ufs_dpu_smmu[6] = s2cr; native_ufs_dpu_smmu[7] = cbar; native_ufs_dpu_smmu[9] = sctlr;
}
static bool none() {Display d; d.takePlainBuffers(); return !d.plainBytes && !d.plainMap && !gAlive && !d.ensureScratch(1920, 1080);}
int main() {
    assert(none());                                                     // the stream was not read
    stream(3, 1u << 16, 1); assert(none());                             // translated by the boot loader
    stream(3, 1u << 16, 0);
    native_ufs_dpu_state = 0x80000000u; assert(none()); native_ufs_dpu_state = 0;
    {
        Display d; d.takePlainBuffers();
        assert(d.plainBytes == kEach && gAlive == 1);
        for (uint64_t i = 0; i < 2ull * kEach; i += 4093) assert(!static_cast<unsigned char *>(d.plainMap->bytes)[i]);
        assert(d.ensureScratch(1920, 1080) && d.scratchStride == 7680 && d.scratchBytes == 7680u * 1080u);
        assert(d.scratchIova == kBase && d.scratchVa == d.plainMap->bytes);
        d.turnPlain(); assert(d.scratchIova == kBase + kEach && d.scratchVa == static_cast<char *>(d.plainMap->bytes) + kEach);
        d.turnPlain(); assert(d.scratchIova == kBase && d.scratchVa == d.plainMap->bytes);
        assert(d.ensureScratch(3840, 2160) && !d.ensureScratch(3840, 2400) && !d.ensureScratch(0, 1080));
        d.takePlainBuffers(); assert(gAlive == 1);                      // once
    }
    assert(!gAlive);
    gLow = false;                                                       // 8 GB: the kernel has nothing below 4 GiB
    {Display d; d.takePlainBuffers(); assert(d.plainBytes == kEach && gAlive == 1 && d.ensureScratch(3840, 2160));}
    assert(!gAlive);
    gLow = true;
    gNoMemory = true; assert(none()); gNoMemory = false;
    gKeptTo -= PAGE_SIZE; assert(none()); gKeptTo += PAGE_SIZE;         // the last page is the kernel's
    gKeptFrom += PAGE_SIZE; assert(none()); gKeptFrom -= PAGE_SIZE;
    gMapFails = true; assert(none());
    printf("PASS: ShengExternalDisplay untranslated buffers\n");
}
""".replace('kBase', f"{values['kExtPlainBase']:#x}u").replace('kEach', f"{values['kExtPlainEach']:#x}u"))
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-Wno-address', '-Wno-unused-function', '-Wno-nonnull-compare', '-O1', '-g',
                    '-fsanitize=address,undefined', '-I', str(PACKAGE), '-I', str(t), str(t / 'plain_host.cpp'), '-o', str(t / 'plain')], check=True)
    print(subprocess.run([str(t / 'plain')], check=True, capture_output=True, text=True).stdout.strip())

# A frame waits for the GPU driver that runs, for a quarter of a second at most: 0.4.6 waited for the other driver's fences for ever, and
# macOS had a second screen that stayed black.
with tempfile.TemporaryDirectory() as tmp:
    t = Path(tmp)
    (t / 'fence.inc').write_text(extract_brace_block(ext_src, 'bool gpuWrote('))
    limit = re.search(r'^    static constexpr uint64_t kGpuWaitNs = .*$', ext_src, re.M)[0]
    (t / 'fence_host.cpp').write_text(r"""#include <cassert>
#include <cstdint>
#include <cstdio>
struct OSObject {};
struct OriginalLegacySwapRequest {};
struct Timer {unsigned arms = 0; void setTimeoutUS(unsigned) {++arms;}};
static unsigned gLogs;
static void IOLog(const char *) {++gLogs;}
static uint64_t gNow = 1;
static uint64_t mach_absolute_time() {return gNow;}
static void absolutetime_to_nanoseconds(uint64_t t, uint64_t *ns) {*ns = t;}
static bool gKnown, gReady; static uint32_t gSubmitted, gRetired; static unsigned gAsked; static const void *gSurface;
#if FENCES
static bool native_adreno_fences(uint32_t *s, uint32_t *r) {if (!gKnown) return false; *s = gSubmitted; *r = gRetired; return true;}
#else
static bool (*const native_adreno_fences_at)(uint32_t *, uint32_t *) = nullptr;
#define native_adreno_fences (*native_adreno_fences_at)
#endif
#if SURFACES
static bool liuqin_gpu_surface_ready(const void *surface, uint32_t ms) {assert(!ms); ++gAsked; gSurface = surface; return gReady;}
#else
static bool (*const liuqin_gpu_surface_ready_at)(const void *, uint32_t) = nullptr;
#define liuqin_gpu_surface_ready (*liuqin_gpu_surface_ready_at)
#endif
struct Display {
    const OriginalLegacySwapRequest *fenceFor = nullptr;
    uint32_t fenceTarget = 0; uint64_t fenceSince = 0; bool fenceCaptured = false, lateLogged = false;
    Timer timer; Timer *fenceTimer = &timer;
LIMIT
#include "fence.inc"
};
int main() {
    OriginalLegacySwapRequest a, b; OSObject surface; Display d;
#if !FENCES && !SURFACES
    assert(d.gpuWrote(&a, &surface) && !d.timer.arms);                  // no GPU driver at all
#endif
#if SURFACES
    // The driver that runs is LiuqinGpu: the other one knows nothing.
    assert(!d.gpuWrote(&a, &surface) && gSurface == &surface && d.timer.arms == 1);
    gNow += 200000; assert(!d.gpuWrote(&a, &surface) && d.timer.arms == 2);
    gReady = true; assert(d.gpuWrote(&a, &surface) && !d.fenceFor && d.timer.arms == 2 && !gLogs);
    gReady = false; assert(!d.gpuWrote(&b, &surface));                  // its own wait, not the rest of the one before
#endif
#if FENCES
    // Apple's compiler's driver: the fences given out before the frame, and a busy lock after that is not an answer.
    const unsigned asked = gAsked, arms = d.timer.arms;
    gKnown = true; gSubmitted = 7; gRetired = 5; gReady = true;
    assert(!d.gpuWrote(&a, &surface));
    gSubmitted = 9; gKnown = false; assert(!d.gpuWrote(&a, &surface));
    gKnown = true; gRetired = 7; assert(d.gpuWrote(&a, &surface) && gAsked == asked && d.timer.arms == arms + 2);
    gSubmitted = 8; gRetired = 7;
#endif
#if FENCES || SURFACES
    // Never done: shown all the same after the limit, and said once.
    gReady = false;
    for (unsigned n = 1; n <= 2; ++n) {
        d.fenceFor = nullptr;
        assert(!d.gpuWrote(&b, &surface));
        gNow += Display::kGpuWaitNs - 1; assert(!d.gpuWrote(&b, &surface));
        gNow += 1; assert(d.gpuWrote(&b, &surface) && !d.fenceFor && gLogs == 1);
    }
#endif
    d.fenceTimer = nullptr; assert(d.gpuWrote(&a, &surface));           // nothing would ask again
}
""".replace('LIMIT', limit))
    for fences, surfaces in ((0, 0), (1, 0), (0, 1), (1, 1)):
        exe = t / f'fence{fences}{surfaces}'
        subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-Wno-address', '-Wno-unused', '-Wno-nonnull-compare', '-O1', '-g',
                        '-fsanitize=address,undefined', f'-DFENCES={fences}', f'-DSURFACES={surfaces}', '-I', str(t), str(t / 'fence_host.cpp'),
                        '-o', str(exe)], check=True)
        subprocess.run([str(exe)], check=True)
    print("PASS: a frame waits for the GPU driver that runs, and not for ever")

# The external display's frames on their way to the GPU: one at a time, back exactly once, and none for a client that is gone.
with tempfile.TemporaryDirectory() as tmp:
    t = Path(tmp)
    for name in ('IOKit/IOLocks.h', 'IOKit/IOMemoryDescriptor.h', 'IOKit/IOReturn.h', 'kern/clock.h'):
        (t / name).parent.mkdir(exist_ok=True)
        (t / name).write_text('#include "host.h"\n')
    (t / 'host.h').write_text(r"""#pragma once
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <mutex>
using IOReturn = int;
enum : int {kIOReturnSuccess, kIOReturnNotReady, kIOReturnAborted, kIOReturnTimeout, kIOReturnNotFound};
enum {THREAD_AWAKENED, THREAD_TIMED_OUT, THREAD_ABORTSAFE};
struct IOMemoryDescriptor {int held = 1; void retain() {++held;} void release() {--held;}};
struct IOLock {std::mutex m; std::condition_variable_any c;};
inline IOLock *IOLockAlloc() {static IOLock one; return &one;}
inline void IOLockLock(IOLock *l) {l->m.lock();}
inline void IOLockUnlock(IOLock *l) {l->m.unlock();}
inline void IOLockWakeup(IOLock *l, void *, bool) {l->c.notify_all();}
using Clock = std::chrono::steady_clock;
#define __OSAbsoluteTime(t) (t)
inline void clock_interval_to_deadline(uint32_t n, uint32_t scale, uint64_t *out) {*out = (Clock::now().time_since_epoch() + std::chrono::nanoseconds(uint64_t(n) * scale)).count();}
inline int IOLockSleepDeadline(IOLock *l, void *, uint64_t until, int) {
    return l->c.wait_until(l->m, Clock::time_point(Clock::duration(until))) == std::cv_status::timeout ? THREAD_TIMED_OUT : THREAD_AWAKENED;
}
""")
    (t / 'frames.cpp').write_text(r"""#include "ExternalFrames.h"
#include <cassert>
#include <cstdio>
#include <thread>
static ExternalFrames f;
int main() {
    IOMemoryDescriptor both, a, b; ExternalFrame got{};
    const ExternalFrame what = {0, 1920, 1080, 7680, 7680, 4096};
    assert(!f.memory() && !f.offer(&a, what) && !f.finish(1) && !f.abandon() && f.wait(1, &got) == kIOReturnNotReady);
    assert(f.begin(&both) && both.held == 2 && f.memory() == &both && both.held == 3);
    assert(!f.offer(&a, what) && a.held == 1);                          // nobody takes frames yet
    assert(f.wait(1, &got) == kIOReturnTimeout);
    const uint64_t first = f.offer(&a, what);
    assert(first & kExternalFrame && a.held == 2 && !f.offer(&b, what) && b.held == 1);
    assert(!f.delivered_surface(first) && !f.finish(first));            // not handed out
    assert(!f.wait(1, &got) && got.sequence == first && got.target == 4096 && got.width == 1920);
    assert(f.wait(1, &got) == kIOReturnTimeout);                        // and only once
    assert(f.delivered_surface(first) == &a && a.held == 3 && !f.delivered_surface(first + 1));
    a.release();
    assert(!f.finish(first + 1) && f.finish(first) && !f.finish(first) && a.held == 1);
    // The display no longer waits for a late one, whose answer is not the next one's.
    const uint64_t late = f.offer(&a, what);
    assert(!f.wait(1, &got) && late != first);
    f.withdraw();
    assert(a.held == 1);
    const uint64_t next = f.offer(&b, what);
    assert(!f.finish(late) && !f.wait(1, &got) && got.sequence == next && !f.finish(late) && f.finish(next) && b.held == 1);
    // A client that waits is woken by a frame, and by its own end.
    IOReturn status = -1;
    std::thread client([&] {status = f.wait(1000, &got);});
    uint64_t sequence = 0;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    sequence = f.offer(&a, what);
    client.join();
    assert(sequence && !status && got.sequence == sequence);
    assert(f.abandon() == sequence && a.held == 1 && !f.abandon() && !f.offer(&a, what));
    std::thread gone([&] {status = f.wait(1000, &got);});
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    assert(!f.abandon());
    gone.join();
    assert(status == kIOReturnAborted && both.held == 3);
    std::puts("PASS: an external display's frames on their way to the GPU");
}
""")
    subprocess.run(['c++', '-std=c++17', '-Wall', '-Wextra', '-Werror', '-Wno-attributes', '-Wno-changes-meaning', '-g', '-fsanitize=address,undefined', '-I', tmp, '-I', str(PACKAGE),
                    str(t / 'frames.cpp'), '-pthread', '-o', str(t / 'frames')], check=True)
    subprocess.run([str(t / 'frames')], check=True)

# A second screen without memory for its frames is never shown to macOS.
plug = extract_brace_block(ext_src, 'void handleHotplugOnGate(')
assert plug.index('if (!plainBytes && !translated())') < plug.index('sheng_dp_dpu_start(') < plug.index('native_legacy_hotplug_notify(this, 1)')

print('PASS: sheng USB-C DP host tests and wiring invariants')
