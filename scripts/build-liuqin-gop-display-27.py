#!/usr/bin/env python3
"""Bind the owned GOP backend to the original IOMobileFramebufferLegacy of the iPadOS 27 (24A446) fileset.

The class ABI (vtable targets and diversities, instance size, field offsets, original bindings) comes from the reviewed fixture
legacy-display-24A446.json. The kernel is arm64e: every vtable entry of the owned subclass must carry the diversity the original
callers authenticate with, so every original slot is declared under a name whose discriminator is that slot's diversity. Original
code is bound at its fileset address plus the collection slide; no original instruction or vtable is changed.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import struct
import subprocess
import sys
from kernel_target import ARCH, IOS_VERSION, TRIPLE

_parser = argparse.ArgumentParser(add_help=False)
_parser.add_argument('--pagesize', default=os.environ.get('UNIXNU_PAGE_SIZE') or '16384')
_cli_args, _ = _parser.parse_known_args()
PAGE_SIZE = int(_cli_args.pagesize)
if PAGE_SIZE not in (4096, 16384):
    raise SystemExit(f'Unsupported --pagesize {PAGE_SIZE} (expected 4096 or 16384)')
# The OS profile's build selects the class fixtures: the reviewed iPadOS 27 ones, or the macOS 27.3 ones that
# gen-board-abi.py writes from the symbols of the macOS collection.
BUILD = os.environ.get('UNIXNU_IPSW_BUILD') or '24A446'
MACOS = os.environ.get('UNIXNU_XNU_TARGET') == 'macosx'
if ARCH != 'arm64e' or IOS_VERSION.split('.')[0] != '27' or (BUILD, MACOS) not in (('24A446', False), ('26C5035r', True)):
    raise SystemExit('This Legacy display builder supports arm64e iPadOS 27 (24A446) and macOS 27.3 (26C5035r).')
ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/native-legacy-display'
OUT.mkdir(parents=True, exist_ok=True)
sys.path.insert(0, str(ROOT / 'kits/XnuPrelink'))
ABI_PATH = Path(__file__).resolve().with_name(f'legacy-display-{BUILD}.json')
abi = json.loads(ABI_PATH.read_text())
# IOService's vtable length in this kernel and the pure-virtual target of the collection: fixed for iPadOS 27, recorded
# in the fixture for macOS.
BASE = abi.get('base_slots', 168)
slide = int(abi['collection_slide'], 16)
# Original targets are fixed collection addresses. XnuPrelink recomputes the
# BTI/B adapter displacement after placing native text; no prior build is needed.
slots = [(int(t, 16), int(d, 16)) for t, d in abi['slots']]
D, R, N = abi['display'], abi['request'], abi.get('notify', {})


def run(cmd, **kw):
    return subprocess.check_output([str(x) for x in cmd], timeout=300, **kw)


def require(v, why):
    if not v:
        raise SystemExit(why)


def sha(p):
    return hashlib.sha256(Path(p).read_bytes()).hexdigest()


def discriminator(name):
    """clang ptrauth_string_discriminator: SipHash-2-4 with the fixed key, modulo 0xffff, plus one."""
    mask = (1 << 64) - 1
    rotl = lambda x, b: ((x << b) | (x >> (64 - b))) & mask  # noqa: E731
    key = bytes([0xb5, 0xd4, 0xc9, 0xeb, 0x79, 0x10, 0x4a, 0x79, 0x6f, 0xec, 0x8b, 0x1b, 0x42, 0x87, 0x81, 0xd4])
    k0, k1 = struct.unpack('<2Q', key)
    v = [0x736f6d6570736575 ^ k0, 0x646f72616e646f6d ^ k1, 0x6c7967656e657261 ^ k0, 0x7465646279746573 ^ k1]

    def rounds(n):
        for _ in range(n):
            v[0] = (v[0] + v[1]) & mask; v[1] = rotl(v[1], 13) ^ v[0]; v[0] = rotl(v[0], 32)
            v[2] = (v[2] + v[3]) & mask; v[3] = rotl(v[3], 16) ^ v[2]
            v[0] = (v[0] + v[3]) & mask; v[3] = rotl(v[3], 21) ^ v[0]
            v[2] = (v[2] + v[1]) & mask; v[1] = rotl(v[1], 17) ^ v[2]; v[2] = rotl(v[2], 32)
    data = name.encode()
    full = len(data) & ~7
    for i in range(0, full, 8):
        m = struct.unpack_from('<Q', data, i)[0]
        v[3] ^= m; rounds(2); v[0] ^= m
    b = len(data) << 56 & mask
    for i, c in enumerate(data[full:]):
        b |= c << (8 * i)
    v[3] ^= b; rounds(2); v[0] ^= b; v[2] ^= 0xff; rounds(4)
    return (v[0] ^ v[1] ^ v[2] ^ v[3]) % 0xffff + 1


# Prototypes of the original slots the owned backend overrides or calls; every other slot is an opaque dispatch target.
PROTOTYPES = {
    'isMainDisplay': 'bool isMainDisplay()', 'getDotPitch': 'IOReturn getDotPitch(uint32_t *)',
    'supportedFrameInfo': 'IOReturn supportedFrameInfo(uint32_t,uint32_t *,char *,uint32_t *)=0',
    'getDisplayDimensions': 'void getDisplayDimensions(uint32_t *,uint32_t *)', 'startHardware': 'bool startHardware()',
    'kickSwapQueue': 'void kickSwapQueue()', 'completeCurrentSwap': 'void completeCurrentSwap()',
    'validateSwap': 'bool validateSwap(const OriginalLegacySwapRequest *)',
    'getRefreshAttributes': 'bool getRefreshAttributes(uint64_t *,bool)',
    'collectCompletionReports': 'IOReturn collectCompletionReports(uint32_t,void *,uint32_t *,uint32_t)=0',
    'applyStateRequest': 'int applyStateRequest(OriginalLegacyStateRequest *,bool)',
    # Slot 366: swap_wait_gated calls it (this only, result logged) after a swap waited 5 s, then cancels its own queue (slot 367).
    'cancelSwapsAfterTimeout': 'bool cancelSwapsAfterTimeout()',
    # Slot 316 initializes optional family state and returns void; x0 is not an IOSurface result.
    'create_default_fb_surface': 'void create_default_fb_surface()',
    # Slot 367 (macOS 26C5035r) / 263 (iPadOS 24A446): IOMobileFramebuffer::protection_bits() (div 0x3ede)
    # feeds IOMobileFramebufferGetProtectionOptions (selector 82); returning 0 prevents protected IOSurfaces.
    'protectionBits': 'uint64_t protectionBits()'}
# A macOS fixture carries its own prototypes (the reference labels plus the family hooks it implements).
PROTOTYPES = abi.get('prototypes', PROTOTYPES)
by_slot = {slot: name for name, slot in abi['methods'].items()}
PURE_TARGET = int(abi['pure_target'], 16) if 'pure_target' in abi else slots[214][0]
pure = {i for i, (t, _) in enumerate(slots) if t == PURE_TARGET}
renames = []
for base, (name, suffix) in abi['names'].items():
    mangled = f'_ZN25IOMobileFramebufferLegacy{len(name)}{name}{suffix}'
    slot = abi['methods'].get(base) or int(base[len('opaque'):])
    require(discriminator(mangled) == slots[slot][1], f'Reviewed name {name} has the diversity of slot {slot}')
    renames.append(f'#define {base} {name}\n')
leaves = ' '.join(f'LEAF({i})' for i in abi['leaves'])
# The macOS family's swap request and notification fields (gen-board-abi.py); the iPadOS header has none of them.
MACOS_CONSTANTS = ('#define NATIVE_LEGACY_MACOS 1\n'
    f"static constexpr unsigned kLegacyCurrentSwap={D['current']};\n"
    f"static constexpr unsigned kRequestDropReasons={R.get('drop_reasons', 0)},kRequestSwapInfoA={R.get('swap_info_a', 0)},kRequestSwapInfoB={R.get('swap_info_b', 0)};\n"
    f"static constexpr unsigned kLegacySwapInfoTime={D.get('swap_info_time', 0)},kLegacySwapInfoHeld={D.get('swap_info_held', 0)};\n"
    f"static constexpr unsigned kNotifyAsyncReference={N.get('async_reference', 0)},kNotifyMask={N.get('mask', 0)},kNotifyLastTime={N.get('last_time', 0)};\n"
    ) if MACOS else ''
PROTECTION_DEFINE = '#define NATIVE_LEGACY_PROTECTION_BITS 1\n' if 'protectionBits' in abi['methods'] else ''
header = f'''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Opaque ABI storage for the original iPadOS 27 (24A446) class, generated from {ABI_PATH.name}. Each original slot is declared
// under a name whose pointer-authentication discriminator is the original slot's diversity (the names below), so original
// callers authenticate the owned subclass's entries. Only qualified base prototypes may be called from source.
#pragma once
#include <IOKit/IOService.h>
#include <libkern/libkern.h>
extern "C" OSObject *native_legacy_default_surface_create(OSObject *,uint32_t,uint32_t);
struct OriginalLegacySwapRequest;
struct OriginalLegacyStateRequest {{uint32_t skipRequested,requested,skipPowered,powered;uint8_t changed;uint8_t pad[11];}};
static constexpr unsigned kLegacyVsyncClients={D['vsync_clients']};
static constexpr unsigned kRequestRect0={R['rect0']},kRequestRect1={R['rect1']},kRequestMasks={R['masks']},kRequestOptions={R['options']},kRequestDims={R['dims']},kRequestSurfaces={R['surfaces']},kRequestNext={R['next']};
#define NATIVE_LEGACY_LEAVES(LEAF) {leaves}
#define NATIVE_LEGACY_DEFAULT_SURFACE 1
#define NATIVE_LEGACY_CANCEL_SWAPS 1
{PROTECTION_DEFINE}{MACOS_CONSTANTS}static constexpr unsigned kLegacyDefaultSurface={D['default_surface']};
{''.join(renames)}class IOMobileFramebufferLegacy : public IOService {{
 OSDeclareAbstractStructors(IOMobileFramebufferLegacy)
 unsigned char originalPrivate[{abi['instance_size']}-sizeof(IOService)];
public:
 bool installDefaultSurface(uint32_t width,uint32_t height) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  OSObject *root=nullptr,*surface=nullptr;
  memcpy(&surface,self+kLegacyDefaultSurface,sizeof(surface));
  if(surface)return true;
  memcpy(&root,self+{D['surface_root']},sizeof(root));
  if(!root)return false;
  surface=native_legacy_default_surface_create(root,width,height);
  if(!surface)return false;
  // Transfer the factory reference to the family; its stop path releases this field.
  memcpy(self+kLegacyDefaultSurface,&surface,sizeof(surface));
  return true;
 }}
 void installBootDimensions(uint32_t width,uint32_t height) {{
  memcpy(reinterpret_cast<unsigned char *>(this)+{D['width']},&width,4);memcpy(reinterpret_cast<unsigned char *>(this)+{D['height']},&height,4);
 }}
 const OriginalLegacySwapRequest *pendingSwapRequest() const {{
  const OriginalLegacySwapRequest *request=nullptr;
  memcpy(&request,reinterpret_cast<const unsigned char *>(this)+{D['head']},sizeof(request));return request;
 }}
 const OriginalLegacySwapRequest *queuedAfter(const OriginalLegacySwapRequest *request) const {{
  if(!request)return nullptr;
  const OriginalLegacySwapRequest *next=nullptr;
  memcpy(&next,reinterpret_cast<const unsigned char *>(request)+kRequestNext,sizeof(next));return next;
 }}
 // Tail queue: head {D['head']}, tail pointer {D['tail']}, each request's next {R['next']} and previous-link {R['prev']}; the head moves
 // to the current-swap slot {D['current']} for the original completion body.
 bool activateOnlyPendingSwap(const OriginalLegacySwapRequest *request) {{
  auto self=reinterpret_cast<unsigned char *>(this);
  auto bytes=reinterpret_cast<const unsigned char *>(request);
  const void *current=nullptr,*head=nullptr,*tail=nullptr,*next=nullptr,*previous=nullptr;
  memcpy(&current,self+{D['current']},8);memcpy(&head,self+{D['head']},8);memcpy(&tail,self+{D['tail']},8);
  if(!request || current || head!=request)return false;
  memcpy(&next,bytes+{R['next']},8);memcpy(&previous,bytes+{R['prev']},8);
  if(previous!=self+{D['head']})return false;
  if(next) {{
   const void *link=self+{D['head']};
   memcpy(const_cast<unsigned char *>(reinterpret_cast<const unsigned char *>(next))+{R['prev']},&link,8);
  }} else if(tail!=bytes+{R['next']})return false;
  memcpy(self+{D['current']},&request,8);
  if(next) {{memcpy(self+{D['head']},&next,8);}}
  else {{const void *empty=nullptr,*emptyTail=self+{D['head']};memcpy(self+{D['head']},&empty,8);memcpy(self+{D['tail']},&emptyTail,8);}}
  return true;
 }}
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 void systemWillShutdown(IOOptionBits) override;
 IOService *probe(IOService *,SInt32 *) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn newUserClient(task_t,void *,UInt32,IOUserClient **) override;
 IOReturn setPowerState(unsigned long,IOService *) override;
'''
for i in range(BASE, len(slots)):
    if i in by_slot:
        header += f' virtual {PROTOTYPES[by_slot[i]]};\n'
    elif i in pure:
        header += f' virtual __attribute__((noreturn)) void opaque{i}()=0;\n'
    else:
        header += f' virtual __attribute__((deprecated("Unclassified ABI: never call from source"))) void opaque{i}();\n'
header += f'}};\nstatic_assert(sizeof(IOMobileFramebufferLegacy)=={abi["instance_size"]},"Actual original instance extent");\n'
(OUT / 'OriginalLegacyFramebufferABI.h').write_text(header)

# Adapt NativeLegacyDisplay DPU direct scanout to auto-detect liuqin's active DPU 8.1 pipes, CTL, boot IOVA, and stride.
nld_path = ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp'
nld_text = nld_path.read_text()
if 'directBootStride' not in nld_text:
    replacements = [
        (
            '    bool directOn=false,directBoot=true;\n'
            '    static constexpr uint32_t kVig[2]={0x4000,0x6000},kCtlFlush=0x15018,kBootIova=0xb8000000U,kBootStride=0x2fa0;\n'
            '    void startDirect() {\n'
            '        unsigned mode=0;PE_parse_boot_argn("dpu-scanout",&mode,sizeof(mode));\n'
            '        if(mode<2 || !&native_ufs_dpu_map || !&native_ufs_dpu_state || !(native_ufs_dpu_state>>31) || !primary)return;\n'
            '        IODeviceMemory *memory=IODeviceMemory::withRange(0xae01000,0x8f000);\n'
            '        mdpMap=memory?memory->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;\n'
            '        if(memory)memory->release();\n'
            '        directPages=static_cast<uint64_t *>(IOMallocData(8192*sizeof(uint64_t)));\n'
            '        IOWorkLoop *loop=getWorkLoop();\n'
            '        latchTimer=loop?IOTimerEventSource::timerEventSource(this,&NativeLegacyDisplay::latchFired):nullptr;\n'
            '        fenceTimer=loop?IOTimerEventSource::timerEventSource(this,&NativeLegacyDisplay::fenceFired):nullptr;\n'
            '        if(!mdpMap || !directPages || !latchTimer || !fenceTimer || loop->addEventSource(fenceTimer)!=kIOReturnSuccess || loop->addEventSource(latchTimer)!=kIOReturnSuccess) {\n'
            '            OSSafeReleaseNULL(mdpMap);OSSafeReleaseNULL(latchTimer);OSSafeReleaseNULL(fenceTimer);\n'
            '            if(directPages){IOFreeData(directPages,8192*sizeof(uint64_t));directPages=nullptr;}\n'
            '            return;\n'
            '        }\n'
            '        mdp=reinterpret_cast<volatile uint32_t *>(mdpMap->getVirtualAddress());\n'
            '        directOn=true;gDirectDisplay=this;\n'
            '    }',
            '    bool directOn=false,directBoot=true;\n'
            '    uint32_t directPipes[4]={0x4000,0x6000,0,0},directPipeDeltas[4]={0,0,0,0};\n'
            '    unsigned directPipeCount=0;\n'
            '    uint32_t directCtlFlush=0x15018,directFlushMask=0x3;\n'
            '    uint32_t directBootIova=0xb8000000U,directBootStride=0x1c20;\n'
            '    void startDirect() {\n'
            '        unsigned mode=0;PE_parse_boot_argn("dpu-scanout",&mode,sizeof(mode));\n'
            '        if(mode<2 || !&native_ufs_dpu_map || !&native_ufs_dpu_state || !(native_ufs_dpu_state>>31) || !primary)return;\n'
            '        IODeviceMemory *memory=IODeviceMemory::withRange(0xae01000,0x8f000);\n'
            '        mdpMap=memory?memory->map(kIOMapAnywhere|kIOMapInhibitCache):nullptr;\n'
            '        if(memory)memory->release();\n'
            '        directPages=static_cast<uint64_t *>(IOMallocData(8192*sizeof(uint64_t)));\n'
            '        IOWorkLoop *loop=getWorkLoop();\n'
            '        latchTimer=loop?IOTimerEventSource::timerEventSource(this,&NativeLegacyDisplay::latchFired):nullptr;\n'
            '        fenceTimer=loop?IOTimerEventSource::timerEventSource(this,&NativeLegacyDisplay::fenceFired):nullptr;\n'
            '        if(!mdpMap || !directPages || !latchTimer || !fenceTimer || loop->addEventSource(fenceTimer)!=kIOReturnSuccess || loop->addEventSource(latchTimer)!=kIOReturnSuccess) {\n'
            '            OSSafeReleaseNULL(mdpMap);OSSafeReleaseNULL(latchTimer);OSSafeReleaseNULL(fenceTimer);\n'
            '            if(directPages){IOFreeData(directPages,8192*sizeof(uint64_t));directPages=nullptr;}\n'
            '            return;\n'
            '        }\n'
            '        mdp=reinterpret_cast<volatile uint32_t *>(mdpMap->getVirtualAddress());\n'
            '        PE_Video video={};\n'
            '        if(!PE_current_console(&video) && video.v_baseAddr && video.v_rowBytes) {\n'
            '            directBootIova=uint32_t(video.v_baseAddr);\n'
            '            directBootStride=uint32_t(video.v_rowBytes);\n'
            '        }\n'
            '        static constexpr uint32_t kCandPipes[8]={0x4000,0x6000,0x8000,0xa000,0x24000,0x26000,0x28000,0x2a000};\n'
            '        static constexpr uint32_t kCandBits[8]={1u<<0,1u<<1,1u<<2,1u<<18,1u<<11,1u<<12,1u<<24,1u<<25};\n'
            '        directPipeCount=0;directFlushMask=0;\n'
            '        for(unsigned k=0;k<8 && directPipeCount<4;++k) {\n'
            '            const uint32_t p=kCandPipes[k];\n'
            '            const uint32_t srcSize=mdp[p/4];\n'
            '            const uint32_t src0=mdp[(p+0x14)/4];\n'
            '            const uint32_t stride0=mdp[(p+0x24)/4]&0xffffu;\n'
            '            if(srcSize && stride0==directBootStride && src0>=directBootIova && src0<directBootIova+directBootStride) {\n'
            '                directPipes[directPipeCount]=p;\n'
            '                directPipeDeltas[directPipeCount]=src0-directBootIova;\n'
            '                directFlushMask|=kCandBits[k];\n'
            '                ++directPipeCount;\n'
            '            }\n'
            '        }\n'
            '        directCtlFlush=0x15018;\n'
            '        for(unsigned c=0;c<4;++c) {\n'
            '            const uint32_t ctl=0x15000u+c*0x1000u;\n'
            '            if(mdp[(ctl+0xf4u)/4]){directCtlFlush=ctl+0x18u;break;}\n'
            '        }\n'
            '        if(!directPipeCount || !directFlushMask) {\n'
            '            IOLog("dpu-scanout: no active pipe matched boot=0x%x stride=%u; staying on copy path\\n",directBootIova,directBootStride);\n'
            '            return;\n'
            '        }\n'
            '        IOLog("dpu-scanout: active pipes=%u mask=0x%x ctl=0x%x boot=0x%x/%u\\n",\n'
            '              directPipeCount,directFlushMask,directCtlFlush,directBootIova,directBootStride);\n'
            '        directOn=true;gDirectDisplay=this;\n'
            '    }',
        ),
        (
            '    void flip(uint32_t iova,uint32_t stride) {\n'
            '        shownStride=stride;\n'
            '        for(uint32_t vig:kVig){mdp[(vig+0x14)/4]=iova;mdp[(vig+0x24)/4]=stride&0xffff;}\n'
            '        __asm__ volatile("dsb sy" ::: "memory");\n'
            '        mdp[kCtlFlush/4]=0x3;\n'
            '        __asm__ volatile("dsb sy" ::: "memory");\n'
            '    }',
            '    void flip(uint32_t iova,uint32_t stride) {\n'
            '        shownStride=stride;\n'
            '        for(unsigned k=0;k<directPipeCount;++k) {\n'
            '            const uint32_t p=directPipes[k];\n'
            '            mdp[(p+0x14)/4]=iova+directPipeDeltas[k];\n'
            '            mdp[(p+0x24)/4]=stride&0xffff;\n'
            '        }\n'
            '        __asm__ volatile("dsb sy" ::: "memory");\n'
            '        mdp[directCtlFlush/4]=directFlushMask;\n'
            '        __asm__ volatile("dsb sy" ::: "memory");\n'
            '    }',
        ),
        (
            '        gpuTraceEvent(GpuTraceDisplayLatch,0,traceId(latchRequest),mdp[kCtlFlush/4],ns,shownSlot,pendingSlot);\n'
            '        if((mdp[kCtlFlush/4]&0x3) && ns<50000000ull){latchTimer->setTimeoutUS(500);return;}',
            '        gpuTraceEvent(GpuTraceDisplayLatch,0,traceId(latchRequest),mdp[directCtlFlush/4],ns,shownSlot,pendingSlot);\n'
            '        if((mdp[directCtlFlush/4]&directFlushMask) && ns<50000000ull){latchTimer->setTimeoutUS(500);return;}',
        ),
        (
            '    void directToBoot() {\n'
            '        if(!directOn || directBoot)return;\n'
            '        flip(kBootIova,kBootStride);directBoot=true;shownSlot=-1;\n'
            '        native_legacy_direct[8]=native_legacy_direct[8]+1;\n'
            '    }',
            '    void directToBoot() {\n'
            '        if(!directOn || directBoot)return;\n'
            '        flip(directBootIova,directBootStride);directBoot=true;shownSlot=-1;\n'
            '        native_legacy_direct[8]=native_legacy_direct[8]+1;\n'
            '    }',
        ),
    ]
    if all(old_s in nld_text for old_s, _ in replacements):
        for old_s, new_s in replacements:
            nld_text = nld_text.replace(old_s, new_s, 1)
        nld_path.write_text(nld_text)
    else:
        # Newer GopFramebuffer refactored direct scanout for SM8550 DPU 9.0. Liuqin's configured
        # payload uses dpu-scanout=0 (GPU presentation), so retain the upstream direct-scanout code
        # until the SM8475 DPU 8.1 auto-detection is re-ported onto the new driver.
        print('NOTE: NativeLegacyDisplay direct-scanout source changed; retaining upstream code (liuqin uses dpu-scanout=0)')

print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeLegacyDisplay'], text=True), end='')



def macho(data):
    """Load commands, segments and sections of an arm64e relocatable object."""
    magic, cpu, _, _, count = struct.unpack_from('<5I', data)
    require(magic == 0xfeedfacf and cpu == 0x100000c, 'arm64 Mach-O object')
    commands, segments, offset = [], [], 32
    for _ in range(count):
        command, size = struct.unpack_from('<2I', data, offset)
        commands.append((command, offset, size))
        if command == 0x19:
            nsects = struct.unpack_from('<I', data, offset + 64)[0]
            sections = []
            for i in range(nsects):
                at = offset + 72 + 80 * i
                va, length, fileoff = struct.unpack_from('<QQI', data, at + 32)
                sections.append({'name': data[at:at + 16].rstrip(b'\0').decode(), 'va': va, 'size': length,
                                 'fileoff': fileoff, 'command_offset': at})
            segments.append({'sections': sections})
        offset += size
    return {'commands': commands, 'segments': segments}


obj = OUT / 'NativeLegacyDisplay.o'
raw = obj.read_bytes()
image = macho(raw)
st = next(p for c, p, _ in image['commands'] if c == 2)
sy, count, strings, _ = struct.unpack_from('<4I', raw, st + 8)
symbols = []
for i in range(count):
    ix, kind, section, _, va = struct.unpack_from('<IBBHQ', raw, sy + i * 16)
    symbols.append((raw[strings + ix:raw.index(b'\0', strings + ix)].decode(), va, kind))
vtable = next(va for name, va, _ in symbols if name == '__ZTV19NativeLegacyDisplay')
entries = {}
for segment in image['segments']:
    for sec in segment['sections']:
        if sec['va'] <= vtable < sec['va'] + sec['size']:
            ro, rc = struct.unpack_from('<2I', raw, sec['command_offset'] + 56)
            for i in range(rc):
                offset, bits = struct.unpack_from('<2I', raw, ro + i * 8)
                # extern, 8 bytes, ARM64_RELOC_AUTHENTICATED_POINTER
                if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                    word = struct.unpack_from('<Q', raw, sec['fileoff'] + offset)[0]
                    entries[sec['va'] + offset] = (symbols[bits & 0xffffff][0], word)
compiled = [entries.get(vtable + 16 + i * 8) for i in range(len(slots))]
require(all(compiled) and vtable + 16 + len(slots) * 8 not in entries, f'Exact owned {len(slots)}-entry vtable')
for i, (name, word) in enumerate(compiled):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == slots[i][1],
            f'Slot {i} ({name}) signed with IA, address diversity and the original diversity {slots[i][1]:#x}')
legacy_family = range(*(int(x, 16) for x in abi['family_text'])) if 'family_text' in abi else range(0xfffffe000a27c000, 0xfffffe000a29a000)
bindings = {name: int(va, 16) + slide for name, va in abi['bindings'].items()}
owned, native = [], []
for i, (name, _) in enumerate(compiled):
    if name.startswith(('__ZN19NativeLegacyDisplay', '__ZNK19NativeLegacyDisplay')):
        owned.append(i)
    elif '25IOMobileFramebufferLegacy' in name:
        require(i not in pure, f'No unresolved original abstract target at slot {i}')
        require(bindings.get(name, slots[i][0] + slide) == slots[i][0] + slide, 'One original address per name')
        bindings[name] = slots[i][0] + slide
    else:
        require(i < BASE and slots[i][0] not in legacy_family, f'Slot {i} ({name}) is inherited unchanged by the original family')
        native.append(i)
require(pure <= set(owned), 'Every original abstract slot is implemented by the owned backend')
undefined = {n for n, _, k in symbols if k == 1 and 'IOMobileFramebufferLegacy' in n}
require(undefined <= set(bindings), 'Every original-class import is bound: ' + ', '.join(sorted(undefined - set(bindings))))

sdk = run(['xcrun', '--sdk', 'iphoneos', '--show-sdk-path'], text=True).strip()
llvm = Path(run(['brew', '--prefix', 'llvm'], text=True).strip()) / 'bin'
late = OUT / 'NativeLegacyDisplay.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeLegacyDisplay.cpp', obj, late])

# The board probe and the owned support code, compiled with the kernel's own C++ flags.
r = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json').read_text().strip().rstrip(','))
source = ROOT / 'kits/sheng/LegacyDisplayProbe.cpp'


def compile_cpp(src, dst, extra=()):
    cmd, args, i = [], r['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == r['file']:
            cmd.append(str(src))
        elif value == '-o':
            cmd += ['-o', str(dst)]
            i += 1
        elif value in ('-MF', '-MT', '-MJ'):
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-unnecessary-virtual-specifier', '-Wno-c99-designator',
            '-Wno-reorder-init-list', '-Wno-deprecated-enum-enum-conversion', '-I', str(ROOT / '.cache/xnu-work/osfmk'), *extra]
    run(cmd, cwd=r['directory'])


def compile_c(src, dst, recipe='osfmk/DEVELOPMENT/startup.o.json', extra=()):
    """A C board core with the flags of one kernel C file (osfmk for the cores, bsd for the VFS readers)."""
    rc = json.loads((ROOT / 'build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837' / recipe).read_text().strip().rstrip(','))
    cmd, args, i = [], rc['arguments'], 0
    while i < len(args):
        value = args[i]
        if value == rc['file']:
            cmd.append(str(src))
        elif value in ('-o', '-MF', '-MT', '-MJ'):
            if value == '-o':
                cmd += ['-o', str(dst)]
            i += 1
        elif value == '-Xclang' and args[i + 1].startswith('-W'):
            i += 1
        elif not value.startswith('-W'):
            cmd.append(value)
        i += 1
    cmd += ['-Wall', '-Wextra', '-Werror', '-mgeneral-regs-only', '-I', str(ROOT / '.cache/xnu-work/osfmk'), '-I', str(ROOT / 'kits/sheng'), *extra]
    run(cmd, cwd=rc['directory'])


compile_cpp(source, OUT / 'LegacyDisplayProbe.o')
support = OUT / 'LegacyDisplaySupport27.cpp'
support.write_text('''// SPDX-License-Identifier: BSD-2-Clause-Patent
// Generated by build-gop-legacy-display-27.py. The iPadOS 27 IOSurface has no allocation-size getter: bound the copy by the
// surface's memory descriptor instead. Board probes not yet built for iPadOS 27 start nothing.
#include <IOKit/IOLocks.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSNumber.h>
extern "C" IOMemoryDescriptor *native_legacy_surface_descriptor(OSObject *);
extern "C" OSObject *native_legacy_surface_create(OSObject *,void *,OSDictionary *);
extern "C" IOReturn native_legacy_surface_allocate(OSObject *);
extern "C" uint64_t native_legacy_surface_width(OSObject *),native_legacy_surface_height(OSObject *);
extern "C" uint64_t native_legacy_surface_stride(OSObject *);
extern "C" uint32_t native_legacy_surface_format(OSObject *),native_legacy_surface_planes(OSObject *);
extern "C" OSObject *native_legacy_default_surface_create(OSObject *root,uint32_t width,uint32_t height) {
    if(!root || !width || !height || width>16384 || height>16384)return nullptr;
    const uint64_t stride=(uint64_t(width)*4+127)&~uint64_t(127);
    const uint64_t bytes=(stride*height+4095)&~uint64_t(4095);
    OSDictionary *properties=OSDictionary::withCapacity(6);
    if(!properties)return nullptr;
    const char *keys[]={"IOSurfaceWidth","IOSurfaceHeight","IOSurfaceBytesPerRow",
                        "IOSurfaceBytesPerElement","IOSurfacePixelFormat","IOSurfaceAllocSize"};
    const uint64_t values[]={width,height,stride,4,0x42475241,bytes};
    bool valid=true;
    for(unsigned i=0;i<6 && valid;++i) {
        OSNumber *number=OSNumber::withNumber(values[i],64);
        valid=number && properties->setObject(keys[i],number);
        if(number)number->release();
    }
    OSObject *surface=valid?native_legacy_surface_create(root,nullptr,properties):nullptr;
    properties->release();
    if(!surface){printf("sheng-fb: default surface factory failed\\n");return nullptr;}
    IOReturn status=native_legacy_surface_allocate(surface);
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);
    valid=status==kIOReturnSuccess && memory && memory->getLength()>=bytes &&
          native_legacy_surface_width(surface)==width && native_legacy_surface_height(surface)==height &&
          native_legacy_surface_stride(surface)==stride && native_legacy_surface_format(surface)==0x42475241 &&
          native_legacy_surface_planes(surface)==0;
    printf("sheng-fb: default surface %p status 0x%x valid %u %ux%u stride %llu bytes %llu\\n",
           surface,status,valid,width,height,stride,bytes);
    if(!valid){surface->release();return nullptr;}
    return surface;
}
extern "C" uint64_t native_legacy_surface_allocation(OSObject *surface) {
    IOMemoryDescriptor *memory=native_legacy_surface_descriptor(surface);return memory?memory->getLength():0;
}
// The board diagnostic page is not drawn on iPadOS 27: the keystore service's extension rows go nowhere.
extern "C" {char boot_progress_ext[8][48];}
// No boot progress animation runs on iPadOS 27: the scanout is always free and no pulse anchors to the framebuffer.
extern "C" int boot_progress_prepare_scanout(void) {return 1;}
extern "C" void boot_progress_cancel_scanout(void) {}
extern "C" void boot_progress_stage(const char *) {}
extern "C" int boot_progress_pulse_anchor(uintptr_t,uint64_t,unsigned,unsigned,unsigned) {return 0;}
// Optional GPU/DPU/trace symbols: hidden weak no-op defaults so ld emits zero chained fixup imports.
// When no GPU driver is linked, report 0/0 fences ready so DPU direct scanout does not stall waiting on a GPU fence.
extern "C" __attribute__((weak, visibility("hidden"))) bool native_adreno_fences(uint32_t *submitted, uint32_t *retired) {
    if (submitted) *submitted = 0;
    if (retired) *retired = 0;
    return true;
}
extern "C" __attribute__((weak, visibility("hidden"))) bool native_adreno_fences_detail(uint32_t *submitted, uint32_t *retired, uint32_t *detail) {
    if (submitted) *submitted = 0;
    if (retired) *retired = 0;
    if (detail) {detail[0] = 0; detail[1] = 0; detail[2] = 0;}
    return true;
}
extern "C" __attribute__((weak, visibility("hidden"))) uint32_t native_ufs_dpu_map(unsigned, const uint64_t *, unsigned) {return 0;}
extern "C" __attribute__((weak, visibility("hidden"))) volatile uint32_t native_ufs_dpu_state = 0;
extern "C" __attribute__((weak, visibility("hidden"))) int native_gpu_trace_enabled(void) {return 0;}
extern "C" __attribute__((weak, visibility("hidden"))) void native_gpu_trace_record(uint32_t, uint32_t, const uint64_t *, uint32_t) {}
extern "C" __attribute__((weak, visibility("hidden"))) uint32_t native_gpu_trace_snapshot(void *, uint32_t) {return 0;}
extern "C" __attribute__((weak, visibility("hidden"))) int boot_kthread_report_nth(const char *, unsigned, char *, unsigned, char *, unsigned) {return -1;}
extern "C" __attribute__((weak, visibility("hidden"))) volatile uint32_t native_adreno_method_stats[20][4] = {};
extern "C" __attribute__((weak, visibility("hidden"))) volatile uint32_t native_keyboard_lid_closed = 0;
static IOLock *gLiuqinGccLock = nullptr, *gLiuqinSmmuLock = nullptr;
static IOLock *liuqinGetLock(IOLock **slot) {
    IOLock *lock = __atomic_load_n(slot, __ATOMIC_ACQUIRE);
    if (!lock) {
        IOLock *cand = IOLockAlloc();
        if (!cand) return nullptr;
        if (__atomic_compare_exchange_n(slot, &lock, cand, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) lock = cand;
        else IOLockFree(cand);
    }
    return lock;
}
extern "C" __attribute__((weak, visibility("hidden"))) bool sm8550_apps_smmu_lock(void) {
    IOLock *lock = liuqinGetLock(&gLiuqinSmmuLock);
    if (!lock) return false;
    IOLockLock(lock);
    return true;
}
extern "C" __attribute__((weak, visibility("hidden"))) void sm8550_apps_smmu_unlock(void) {
    if (gLiuqinSmmuLock) IOLockUnlock(gLiuqinSmmuLock);
}
extern "C" __attribute__((weak, visibility("hidden"))) bool sm8550_gcc_update32(volatile uint32_t *reg, uint32_t clear, uint32_t set) {
    if (!reg) return false;
    IOLock *lock = liuqinGetLock(&gLiuqinGccLock);
    if (!lock) return false;
    IOLockLock(lock);
    *reg = (*reg & ~clear) | set;
    __asm__ volatile("dsb sy" ::: "memory");
    const bool ok = (*reg & set) == set && (*reg & (clear & ~set)) == 0;
    IOLockUnlock(lock);
    return ok;
}
// Optional display-standby, DPU vblank/UBWC and external-display hooks of the shared GopFramebuffer.
// liuqin uses the GPU presentation path (dpu-scanout=0); these no-op defaults keep the shared driver's
// weak imports linked without the SM8550 DPU 9.0 backend or panel-standby stack.
extern "C" __attribute__((weak, visibility("hidden"))) volatile uint32_t sheng_system_sleeping = 0;
extern "C" __attribute__((weak, visibility("hidden"))) volatile uint32_t native_external_display_active = 0;
extern "C" __attribute__((weak, visibility("hidden"))) void sheng_display_standby_notify(bool) {}
extern "C" __attribute__((weak, visibility("hidden"))) bool sheng_display_standby_wait_awake(void) {return true;}
extern "C" __attribute__((weak, visibility("hidden"))) void sheng_gpu_note_display_wait(void) {}
extern "C" __attribute__((weak, visibility("hidden"))) int sheng_dpu_vblank_register(void (*)(void *), void *) {return -1;}
extern "C" __attribute__((weak, visibility("hidden"))) void sheng_dpu_vblank_arm(bool) {}
extern "C" __attribute__((weak, visibility("hidden"))) uint64_t sheng_dpu_vblank_last_abs(void) {return 0;}
extern "C" __attribute__((weak, visibility("hidden"))) bool native_dpu_ubwc_ready(void) {return false;}
extern "C" __attribute__((weak, visibility("hidden"))) uint32_t native_dpu_ubwc_hbb(void) {return 0;}
extern "C" __attribute__((weak, visibility("hidden"))) bool native_dpu_query_ubwc_surface(uint64_t, uint32_t *, uint32_t *, uint32_t *, uint32_t *) {return false;}
extern "C" __attribute__((weak, visibility("hidden"))) volatile uint32_t native_ufs_dpu_smmu[24] = {};
extern "C" __attribute__((weak, visibility("hidden"))) void native_dpu_set_scanout_slot(unsigned, uint64_t) {}
extern "C" __attribute__((weak, visibility("hidden"))) bool native_dpu_retain_ubwc_companion(uint64_t, IOMemoryDescriptor **, uint32_t *, uint32_t *, uint32_t *, uint32_t *) {return false;}
extern "C" __attribute__((weak, visibility("hidden"))) bool native_dpu_ubwc_companion_matches(uint64_t, const IOMemoryDescriptor *, bool active) {return !active;}
extern "C" __attribute__((weak, visibility("hidden"))) void sheng_wait_display_ready(uint32_t) {}
''')
compile_cpp(support, OUT / 'LegacyDisplaySupport27.o')
# The keystore state service (AppleKeyStoreState) and its probe, unchanged from iPadOS 17.
keystore_source = ROOT / 'kits/sheng/KeyStoreProbe.cpp'
compile_cpp(keystore_source, OUT / 'KeyStoreProbe.o', ('-I', str(ROOT / 'drivers/AppleKeyStoreState')))
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeKeyStoreEvents'], text=True), end='')
keyevents = ROOT / 'build/apple-key-store-state'
keyevents_late = keyevents / 'NativeKeyStoreEvents.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeKeyStoreEvents.cpp',
     keyevents / 'NativeKeyStoreEvents.o', keyevents_late])
print(run(['python3', ROOT / 'scripts/build-arm-driver.py', 'NativeGOPPresenter'], text=True), end='')
gop = ROOT / 'build/native-gop-presenter'
gop_late = gop / 'NativeGOPPresenter.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeGOPPresenter.cpp',
     gop / 'NativeGOPPresenter.o', gop_late])

# Stage 4A input, backlight and CPUFreq drivers for Xiaomi Pad 6 Pro (liuqin, SM8475).
DEVICE = Path(os.environ.get('UNIXNU_DEVICE') or (ROOT / 'kits/sheng').resolve().parent)
csot_fw = DEVICE / 'firmware/novatek/novatek_nt36532_m81_fw_csot.bin'
tm_fw = DEVICE / 'firmware/novatek/novatek_nt36532_m81_fw_tm.bin'
require(csot_fw.is_file(), f'{csot_fw}: missing NT36532 CSOT touch firmware')
require(tm_fw.is_file(), f'{tm_fw}: missing NT36532 TM touch firmware')
print(run(['python3', ROOT / 'scripts/build-sheng-source-drivers.py', '--tree', ROOT, '--device', DEVICE,
           '--touch-firmware', csot_fw], text=True), end='')
SRC = ROOT / 'build/sheng-source-drivers'
hid_abi_path = Path(__file__).resolve().with_name(f'hid-device-{BUILD}.json')
hid_abi = json.loads(hid_abi_path.read_text())
hid_slots = [(int(t, 16), int(d, 16)) for t, d in hid_abi['slots']]
hid_pure = {i for i, (t, _) in enumerate(hid_slots) if t == PURE_TARGET}


def object_symbols(data):
    commands = macho(data)['commands']
    st = next(p for c, p, _ in commands if c == 2)
    sy, count, strings, _ = struct.unpack_from('<4I', data, st + 8)
    found = []
    for i in range(count):
        ix, kind, _, _, va = struct.unpack_from('<IBBHQ', data, sy + i * 16)
        found.append((data[strings + ix:data.index(b'\0', strings + ix)].decode(), va, kind))
    return found


def object_vtable(data, found, name, count):
    """[(symbol, signed word)] of the first count entries of vtable name (authenticated pointer relocations)."""
    va = next(v for n, v, _ in found if n == name)
    entries = {}
    for segment in macho(data)['segments']:
        for sec in segment['sections']:
            if sec['va'] <= va < sec['va'] + sec['size']:
                ro, rc = struct.unpack_from('<2I', data, sec['command_offset'] + 56)
                for i in range(rc):
                    offset, bits = struct.unpack_from('<2I', data, ro + i * 8)
                    if bits >> 27 & 1 and bits >> 25 & 3 == 3 and bits >> 28 == 11:
                        entries[sec['va'] + offset] = (found[bits & 0xffffff][0],
                                                       struct.unpack_from('<Q', data, sec['fileoff'] + offset)[0])
    return [entries.get(va + 16 + i * 8) for i in range(count)]


# The keyboard cover's HID devices (KeyboardCover.cpp) and the pen's (LiuqinPen.cpp) with the command NativeHidInput was compiled with: the same public IOHIDFamily
# headers, so its IOHIDDevice virtuals sign with the original discriminators and bind to the same original entries.
KEYBOARD_DIR = OUT / 'keyboard'
KEYBOARD_DIR.mkdir(exist_ok=True)
hid_command = json.loads((SRC / 'NativeHidInput.command.json').read_text())
hid_source = next(a for a in hid_command if a.endswith('NativeHidInput.cpp'))
for stem in ('KeyboardCover', 'LiuqinPen'):
    device_command, i = [], 0
    while i < len(hid_command):
        value = hid_command[i]
        if value == hid_source:
            device_command.append(str(ROOT / f'kits/sheng/{stem}.cpp'))
        elif value in ('-o', '-MF'):
            device_command += [value, str(KEYBOARD_DIR / (stem + ('.o' if value == '-o' else '.d')))]
            i += 1
        elif value != '-DNATIVE_HID_SOURCE_API=1':
            device_command.append(value)
        i += 1
    run(device_command, cwd=r['directory'])

hid_bindings = {n: int(v, 16) + slide for n, v in hid_abi['bindings'].items()}
by_diversity = {}
for i, (_, d) in enumerate(hid_slots):
    by_diversity.setdefault(d, []).append(i)
hid_vtables = []
slot_of = {}
for hid_object in (SRC / 'NativeHidInput.o', KEYBOARD_DIR / 'KeyboardCover.o', KEYBOARD_DIR / 'LiuqinPen.o'):
    hid_raw = hid_object.read_bytes()
    hid_found = object_symbols(hid_raw)
    vtables = [n for n, _, k in hid_found if n.startswith('__ZTV') and k != 1 and '9MetaClassE' not in n]
    for vt_name in vtables:
        for i, entry in enumerate(object_vtable(hid_raw, hid_found, vt_name, len(hid_slots))):
            if entry and '11IOHIDDevice' in entry[0]:
                require(slot_of.setdefault(entry[0], i) == i, f'{entry[0]}: one slot in every owned vtable')
    for name in sorted({n for n, _, k in hid_found if k == 1 and ('11IOHIDDevice' in n)} - set(hid_bindings)):
        if name in slot_of:
            slot = slot_of[name]
        else:
            matches = by_diversity.get(discriminator(name[1:]), [])
            require(len(matches) == 1, f'{name}: one original IOHIDDevice slot with its discriminator')
            slot = matches[0]
        require(slot not in hid_pure, f'{name}: not an abstract original slot')
        hid_bindings[name] = hid_slots[slot][0] + slide
    for vt_name in vtables:
        entries = object_vtable(hid_raw, hid_found, vt_name, len(hid_slots))
        require(all(entries), f'{vt_name}: at least the {len(hid_slots)} IOHIDDevice entries')
        for i, (name, word) in enumerate(entries):
            require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == hid_slots[i][1],
                    f'{vt_name} slot {i} ({name}) signed with the original diversity {hid_slots[i][1]:#x}')
            if '11IOHIDDevice' in name:
                require(hid_bindings.get(name) == hid_slots[i][0] + slide, f'{vt_name} slot {i} ({name}) is the original entry')
    hid_vtables += vtables
HID_DATA = {'__ZN11IOHIDDevice10gMetaClassE', '__ZTV11IOHIDDevice'}
hid_text, hid_addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(hid_bindings.items()):
    if name in HID_DATA:
        hid_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        hid_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        hid_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
(OUT / 'hid-bindings.S').write_text(hid_text)
(OUT / 'hid-addresses.S').write_text(hid_addresses)
for stem in ('hid-bindings', 'hid-addresses'):
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / (stem + '.S'), '-o', OUT / (stem + '.o')])
hid_late = OUT / 'NativeHidInput.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeHidInput.cpp',
     SRC / 'NativeHidInput.o', hid_late])
# LiuqinKeyboard.cpp registers these classes once IOHIDFamily is loaded, as HidInputProbe does for NativeHidInput.
keyboard_late = KEYBOARD_DIR / 'KeyboardCover.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_KeyboardCover.cpp',
     KEYBOARD_DIR / 'KeyboardCover.o', keyboard_late])
pen_late = KEYBOARD_DIR / 'LiuqinPen.late.o'   # registered by HidInputProbe.cpp
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_LiuqinPen.cpp',
     KEYBOARD_DIR / 'LiuqinPen.o', pen_late])
hid_probe = ROOT / 'kits/sheng/HidInputProbe.cpp'
compile_cpp(hid_probe, OUT / 'HidInputProbe.o')
input_objects = [hid_late, keyboard_late, pen_late, OUT / 'hid-bindings.o', OUT / 'hid-addresses.o', OUT / 'HidInputProbe.o'] + \
    [SRC / (stem + '.o') for stem in ('TouchProbe', 'ButtonProbe', 'GeniSpi', 'NvtProtocol', 'NvtTouchCore', 'NvtFirmware')]
print(f'HID: {len(hid_bindings)} original IOHIDDevice bindings, vtables {hid_vtables} match the original diversities')

# Native macOS IOHIDEventService graphics-tablet stylus service (LiuqinPenService.cpp):
# emits NXEventExt (left/right click, double-click, drag, hover, proximity, 16-bit 4096-level pressure & tilt).
pen_abi_path = Path(__file__).resolve().with_name(f'hid-event-service-{BUILD}.json')
if MACOS and pen_abi_path.is_file():
    PEN_DIR = OUT / 'pen'
    PEN_DIR.mkdir(exist_ok=True)
    pen_macsdk = Path(os.environ.get('UNIXNU_MACOS_SDK') or
                      run(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip())
    pen_khdrs = pen_macsdk / 'System/Library/Frameworks/Kernel.framework/Headers'
    pen_inc = PEN_DIR / 'sdk-hdrs'
    (pen_inc / 'IOKit').mkdir(parents=True, exist_ok=True)
    for sub in ('IOKit/hidevent', 'IOKit/hidsystem', 'HIDDriverKit'):
        dst = pen_inc / sub
        if dst.exists() or dst.is_symlink():
            dst.unlink()
        dst.symlink_to(pen_khdrs / sub)
    tc_dst = pen_inc / 'TargetConditionals.h'
    if tc_dst.exists() or tc_dst.is_symlink():
        tc_dst.unlink()
    tc_dst.symlink_to(pen_macsdk / 'usr/include/TargetConditionals.h')

    pen_command, pi = [], 0
    while pi < len(hid_command):
        val = hid_command[pi]
        if val == hid_source:
            pen_command.append(str(ROOT / 'kits/sheng/LiuqinPenService.cpp'))
        elif val in ('-o', '-MF'):
            pen_command += [val, str(PEN_DIR / ('LiuqinPenService.o' if val == '-o' else 'LiuqinPenService.d'))]
            pi += 1
        elif val != '-DNATIVE_HID_SOURCE_API=1':
            pen_command.append(val)
        pi += 1
    pen_command += ['-I', str(pen_inc), '-I', str(ROOT / 'kits/sheng'), '-Wno-deprecated-declarations', '-Wno-incompatible-sysroot']
    run(pen_command, cwd=r['directory'])

    pen_abi = json.loads(pen_abi_path.read_text())
    pen_slots = [(int(t, 16), int(d, 16)) for t, d in pen_abi['slots']]
    pen_pure = {i for i, (t, _) in enumerate(pen_slots) if t == PURE_TARGET}
    pen_bindings = {n: int(v, 16) + slide for n, v in pen_abi['bindings'].items()}
    pen_by_div = {}
    for i, (_, d) in enumerate(pen_slots):
        pen_by_div.setdefault(d, []).append(i)
    pen_raw = (PEN_DIR / 'LiuqinPenService.o').read_bytes()
    pen_found = object_symbols(pen_raw)
    pen_vtables = [n for n, _, k in pen_found if n.startswith('__ZTV') and k != 1 and '9MetaClassE' not in n]
    pen_slot_of = {}
    for vt_name in pen_vtables:
        for i, entry in enumerate(object_vtable(pen_raw, pen_found, vt_name, len(pen_slots))):
            if entry and '17IOHIDEventService' in entry[0]:
                require(pen_slot_of.setdefault(entry[0], i) == i, f'{entry[0]}: one slot in every owned vtable')
    for name in sorted({n for n, _, k in pen_found if k == 1 and ('17IOHIDEventService' in n)} - set(pen_bindings)):
        if name in pen_slot_of:
            slot = pen_slot_of[name]
        else:
            matches = pen_by_div.get(discriminator(name[1:]), [])
            require(len(matches) == 1, f'{name}: one original IOHIDEventService slot with its discriminator')
            slot = matches[0]
        require(slot not in pen_pure, f'{name}: not an abstract original slot')
        pen_bindings[name] = pen_slots[slot][0] + slide
    for vt_name in pen_vtables:
        entries = object_vtable(pen_raw, pen_found, vt_name, len(pen_slots))
        require(all(entries), f'{vt_name}: at least the {len(pen_slots)} IOHIDEventService entries')
        for i, (name, word) in enumerate(entries):
            require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == pen_slots[i][1],
                    f'{vt_name} slot {i} ({name}) signed with the original diversity {pen_slots[i][1]:#x}')
            if '17IOHIDEventService' in name:
                require(pen_bindings.get(name) == pen_slots[i][0] + slide, f'{vt_name} slot {i} ({name}) is the original entry')
    PEN_DATA = {'__ZN17IOHIDEventService10gMetaClassE', '__ZTV17IOHIDEventService'}
    pen_text, pen_addresses = '.text\n.p2align 2\n', ''
    for name, va in sorted(pen_bindings.items()):
        if name in PEN_DATA:
            pen_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
        else:
            pen_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
            pen_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    (PEN_DIR / 'pen-bindings.S').write_text(pen_text)
    (PEN_DIR / 'pen-addresses.S').write_text(pen_addresses)
    for stem in ('pen-bindings', 'pen-addresses'):
        run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', PEN_DIR / (stem + '.S'), '-o', PEN_DIR / (stem + '.o')])
    pen_late = PEN_DIR / 'LiuqinPenService.late.o'
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_LiuqinPenService.cpp',
         PEN_DIR / 'LiuqinPenService.o', pen_late])
    input_objects += [pen_late, PEN_DIR / 'pen-bindings.o', PEN_DIR / 'pen-addresses.o']
    print(f'PEN: {len(pen_bindings)} original IOHIDEventService bindings, vtables {pen_vtables} match all {len(pen_slots)} original diversities')

# Board drivers: SM8475 EPSS CPUFreq, KTZ8866 Backlight, DPU timing probe, PMK8350 RTC, ADSP+Battery, USB OTG, and TM touch fallback.
board_dir = OUT / 'board'
board_dir.mkdir(exist_ok=True)
KITS = ROOT / 'kits/sheng'
board_objects = []
for stem in ('CpuFreqProbe', 'MemorySpeed', 'ThermalProbe', 'BacklightProbe', 'DisplayTimingProbe', 'BoardClock', 'AdspProbe', 'SlpiProbe', 'BatteryProbe',
             'AudioProbe', 'LiuqinKeyboard') + (('LiuqinSleep',) if MACOS else ()):
    compile_cpp(KITS / (stem + '.cpp'), board_dir / (stem + '.o'))
    board_objects.append(board_dir / (stem + '.o'))
if MACOS:
    # DisplayPort through the USB-C connector (boot argument dp) and its picture's vertical sync, and the panel's rates; nothing runs their static constructors.
    for stem, extra in (('ShengDp', ('-Oz',)), ('LiuqinExtVblank', ()), ('LiuqinPanelRate', ())):
        compile_cpp(KITS / (stem + '.cpp'), board_dir / (stem + '.o'), extra)
        require(all(name != f'__GLOBAL__sub_I_{stem}.cpp' for name, _, _ in object_symbols((board_dir / (stem + '.o')).read_bytes())),
                f'{stem}.cpp has static constructors that nothing runs')
        board_objects.append(board_dir / (stem + '.o'))
BLUETOOTH = Path(os.environ.get('QCA_BLUETOOTH_DIR') or
                 (ROOT / 'drivers/QcaBluetooth' if (ROOT / 'drivers/QcaBluetooth').is_dir() else DEVICE / 'drivers/QcaBluetooth'))
if (BLUETOOTH / 'include/qbt.h').is_file():
    compile_cpp(KITS / 'BluetoothProbe.cpp', board_dir / 'BluetoothProbe.o', ('-I', str(BLUETOOTH / 'include')))
    board_objects.append(board_dir / 'BluetoothProbe.o')
    board_objects += [Path(line.split(' ', 1)[1]) for line in run(
        ['python3', DEVICE / 'scripts/build-qca-bluetooth.py', BLUETOOTH, board_dir / 'qca-bluetooth', '--tree', ROOT],
        text=True).splitlines() if line.startswith('OBJ ')]
    print('Bluetooth (liuqin QCA6490): BluetoothProbe + QcaBluetooth (QCA_WCN6855)')
battery_sources = {
    'ShengBattmgr': ('ShengBattmgr.c', 'ShengBattmgr.h'),
    'ShengChargeAuth': ('ShengChargeAuth.c', 'ShengChargeAuth.h'),
    'ShengBattery': ('ShengBattery.cpp', 'ShengBattmgr.h', 'ShengChargeAuth.h', 'BatteryReserve.h', 'ConnectorTemp.h', 'LiuqinStatus.h', 'PenChargeDecode.h'),
}
battery_revisions = {
    stem: f"liuqin-{stem}-" + hashlib.sha256(
        b''.join(bytes.fromhex(sha(KITS / name)) for name in names)
    ).hexdigest()
    for stem, names in battery_sources.items()
}
for stem in ('AppleARMBacklight', 'ShengBattery', 'ShengAudioService', 'ThermalLevel', 'LiuqinStatus'):
    extra = (f'-DLIUQIN_POWER_REVISION="{battery_revisions[stem]}"',) if stem == 'ShengBattery' else ()
    compile_cpp(KITS / (stem + '.cpp'), board_dir / (stem + '.o'), extra)
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', f'--globalize-symbol=__GLOBAL__sub_I_{stem}.cpp',
         board_dir / (stem + '.o'), board_dir / (stem + '.late.o')])
    board_objects.append(board_dir / (stem + '.late.o'))
for stem in ('GeniI2c', 'Wn8030', 'QcomMdt', 'FatVolume', 'QcomSmem', 'QcomSmp2p', 'QcomGlink', 'QcomQmp', 'QcomRpmh',
             'ShengBattmgr', 'ShengChargeAuth', 'ShengGpr', 'ShengAudioReach', 'LiuqinCs35l41', 'LiuqinScmLock'):
    extra = ()
    if stem == 'ShengBattmgr':
        extra = (f'-DLIUQIN_BATTMGR_REVISION="{battery_revisions[stem]}"',)
    elif stem == 'ShengChargeAuth':
        extra = (f'-DLIUQIN_CHARGE_AUTH_REVISION="{battery_revisions[stem]}"',)
    compile_c(KITS / (stem + '.c'), board_dir / (stem + '.o'), extra=extra)
    board_objects.append(board_dir / (stem + '.o'))
# The start screen, drawn by the same code in the firmware.
BOOT_SCREEN = DEVICE / 'firmware/Platforms/Xiaomi/liuqinPkg/Drivers/BootScreenDxe'
compile_c(KITS / 'BootScreen.c', board_dir / 'BootScreen.o', extra=('-I', str(BOOT_SCREEN)))
board_objects.append(board_dir / 'BootScreen.o')
# Hidden weak defaults for optional sheng diagnostic providers that liuqin does not select.
# BootLog.c and BootDiagExport.c are built with different include contexts (osfmk vs BSD),
# so each gets its own defaults object compiled with its matching kernel recipe.
for stem, recipe in (('BootLog', 'osfmk/DEVELOPMENT/startup.o.json'),
                     ('BootDiagExport', 'bsd/DEVELOPMENT/kern_exec.o.json')):
    diagnostic_defaults_source = OUT / f'Liqin{stem}DiagnosticDefaults.c'
    extra_sources = [KITS / 'ShengPowerPolicy.h'] if stem == 'BootDiagExport' else []
    run([sys.executable, DEVICE / 'scripts/gen-liuqin-weak-defaults.py', diagnostic_defaults_source,
         KITS / f'{stem}.c', *extra_sources], text=True)
    compile_c(diagnostic_defaults_source, OUT / f'Liqin{stem}DiagnosticDefaults.o', recipe)
    board_objects.append(OUT / f'Liqin{stem}DiagnosticDefaults.o')
compile_c(KITS / 'AdspFirmware.c', board_dir / 'AdspFirmware.o', 'bsd/DEVELOPMENT/kern_exec.o.json')
board_objects.append(board_dir / 'AdspFirmware.o')
# The system's own crash reports into the log on the cable (usb=4 only).
compile_c(KITS / 'CrashReportLog.c', board_dir / 'CrashReportLog.o', 'bsd/DEVELOPMENT/kern_exec.o.json')
board_objects.append(board_dir / 'CrashReportLog.o')
# Who uses the processors in the first minutes, into the same log.
compile_c(KITS / 'CpuLog.c', board_dir / 'CpuLog.o')
board_objects.append(board_dir / 'CpuLog.o')
# What the programs that build the desktop wait for after a login, into it as well.
compile_c(KITS / 'LoginLog.c', board_dir / 'LoginLog.o', 'bsd/DEVELOPMENT/kern_exec.o.json')
board_objects.append(board_dir / 'LoginLog.o')
# The desktop's programs before the others after a login.
compile_c(KITS / 'LoginFirst.c', board_dir / 'LoginFirst.o', 'bsd/DEVELOPMENT/kern_exec.o.json')
board_objects.append(board_dir / 'LoginFirst.o')
# Embedded SLPI sensors archive (ZSF1). LIUQIN_SENSORS_FS overrides; otherwise
# build it from the liuqin vendor sensor configs tracked under firmware/sensors so
# fresh installs do not depend on a file left on the Data volume at runtime.
slpi_fs_env = os.environ.get('LIUQIN_SENSORS_FS')
slpi_fs_path = Path(slpi_fs_env) if slpi_fs_env and Path(slpi_fs_env).is_file() else None
sensor_dir = DEVICE / 'firmware/sensors'
if not slpi_fs_path and (sensor_dir / 'sns_reg_config').is_file() and (sensor_dir / 'config').is_dir():
    slpi_fs_path = board_dir / 'sensors.zsf1'
    run(['python3', ROOT / 'scripts/pack-liuqin-sensors.py', '--out', slpi_fs_path,
         '--vendor-config', sensor_dir / 'config', '--sns-reg-config', sensor_dir / 'sns_reg_config'])
slpi_fs_bytes = slpi_fs_path.read_bytes() if slpi_fs_path else b''
require(len(slpi_fs_bytes) > 8, f'SLPI sensors archive missing: set LIUQIN_SENSORS_FS or provide {sensor_dir}')
(board_dir / 'SlpiSensorsFs.c').write_text(
    '/* Optional embedded SLPI sensors ZSF1 archive. */\n#include <stdint.h>\n'
    f'const uint32_t native_slpi_sensors_fs_size = {len(slpi_fs_bytes)}u;\n'
    f'__attribute__((section("__BOOTDATA,__data"))) const uint8_t native_slpi_sensors_fs[{max(1, len(slpi_fs_bytes))}] = {{'
    + (','.join(str(b) for b in slpi_fs_bytes) if slpi_fs_bytes else '0') + '};\n'
)
compile_c(board_dir / 'SlpiSensorsFs.c', board_dir / 'SlpiSensorsFs.o')
board_objects.append(board_dir / 'SlpiSensorsFs.o')
tm_bytes = tm_fw.read_bytes()
(board_dir / 'NvtFirmwareTm.c').write_text(
    '/* Generated vendor TM touch firmware; build output only. */\n#include <stdint.h>\n'
    f'const uint32_t native_touch_firmware_tm_size = {len(tm_bytes)};\n'
    f'__attribute__((section("__BOOTDATA,__data"))) const uint8_t native_touch_firmware_tm[{len(tm_bytes)}] = {{' +
    ','.join(str(b) for b in tm_bytes) + '};\n'
)
compile_c(board_dir / 'NvtFirmwareTm.c', board_dir / 'NvtFirmwareTm.o')
board_objects.append(board_dir / 'NvtFirmwareTm.o')
input_objects += board_objects

# USB device & host mode: SM8475 QcomDwc3 subclasses of original AppleUSBXDCI & AppleUSBXHCI on 24A446.
usb_abi_path = Path(__file__).resolve().with_name(f'usb-xdci-{BUILD}.json')
xhci_abi_path = Path(__file__).resolve().with_name(f'usb-xhci-{BUILD}.json')
usb_abi = json.loads(usb_abi_path.read_text())
usb_slots = [(int(t, 16), int(d, 16)) for t, d in usb_abi['slots']]
usb_methods = {int(k): v for k, v in usb_abi['methods'].items()}
usb_pure = {i for i, (t, _) in enumerate(usb_slots) if t == PURE_TARGET}
USB = DEVICE / 'drivers/QcomDwc3'
require((USB / 'QcomDwc3.cpp').exists(), 'QcomDwc3 module directory')
USB_OUT = board_dir / 'qcom-dwc3'
USB_OUT.mkdir(parents=True, exist_ok=True)
usb_names = ({int(k): v for k, v in usb_abi['macros'].items()} if 'macros' in usb_abi else
             {179: 'XDCI_KEEP_CONFIGURATIONS', 227: 'XDCI_DESIRED_POWER', 267: 'XDCI_TRANSPORT_ACTIVE', 268: 'XDCI_POWER_ON',
              269: 'XDCI_POWER_OFF', 270: 'XDCI_PARAMETERS', 275: 'XDCI_CONTROLLER_RESET', 277: 'XDCI_PERIODIC_USAGE',
              278: 'XDCI_PERIODIC_SET'})
usb_header = '// Generated from the reviewed AppleUSBXDCI fixture; opaque private storage only.\n#pragma once\n#include <IOKit/IOService.h>\n'
for slot, macro in usb_names.items():
    usb_header += f'#define {macro} {usb_methods[slot]["name"]}\n'
usb_header += f'''class AppleUSBXDCI : public IOService {{
 OSDeclareAbstractStructors(AppleUSBXDCI)
 unsigned char originalPrivate[{usb_abi['instance_size']}-sizeof(IOService)];
public:
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 bool terminate(IOOptionBits options=0) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn callPlatformFunction(const OSSymbol *,bool,void *,void *,void *,void *) override;
 IOReturn setPowerState(unsigned long,IOService *) override;
 unsigned long maxCapabilityForDomainState(IOPMPowerFlags) override;
 unsigned long initialPowerStateForDomainState(IOPMPowerFlags) override;
 IOReturn powerStateWillChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;
 IOReturn powerStateDidChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;
'''
for i in range(usb_abi.get('base_slots', 168), len(usb_slots)):
    m = usb_methods[i]
    suffix = '=0' if i in usb_pure else ''
    usb_header += f' virtual {m["returns"]} {m["name"]}({m["parameters"]}){suffix};\n'
usb_header += f'}};\nstatic_assert(sizeof(AppleUSBXDCI)=={usb_abi["instance_size"]},"Original controller instance size");\n'
(USB_OUT / 'OriginalUsbXdciABI.h').write_text(usb_header)

xhci_abi = json.loads(xhci_abi_path.read_text())
xhci_slots = [(int(t, 16), int(d, 16)) for t, d in xhci_abi['slots']]
xhci_methods = {int(k): v for k, v in xhci_abi['methods'].items()}
xhci_names = ({int(k): v for k, v in xhci_abi['macros'].items()} if 'macros' in xhci_abi else
              {188: 'XHCI_DESIRED_POWER', 315: 'XHCI_READ64', 317: 'XHCI_WRITE64'})
xhci_header = '// Generated from the reviewed AppleUSBXHCI fixture; opaque private storage only.\n#pragma once\n#include <IOKit/IOService.h>\n'
xhci_header += 'class IOInterruptEventSource;\nclass IOFilterInterruptEventSource;\n'
for slot, macro in xhci_names.items():
    xhci_header += f'#define {macro} {xhci_methods[slot]["name"]}\n'
xhci_header += f'''class AppleUSBXHCI : public IOService {{
 OSDeclareAbstractStructors(AppleUSBXHCI)
 unsigned char originalPrivate[{xhci_abi['instance_size']}-sizeof(IOService)];
public:
 void free() override;
 bool init(OSDictionary *properties=nullptr) override;
 IOReturn setProperties(OSObject *) override;
 bool didTerminate(IOService *,IOOptionBits,bool *) override;
 void systemWillShutdown(IOOptionBits) override;
 void registerService(IOOptionBits options=0) override;
 bool start(IOService *) override;
 void stop(IOService *) override;
 bool open(IOService *,IOOptionBits options=0,void *arg=nullptr) override;
 void close(IOService *,IOOptionBits options=0) override;
 bool handleOpen(IOService *,IOOptionBits,void *) override;
 void handleClose(IOService *,IOOptionBits) override;
 bool handleIsOpen(const IOService *) const override;
 bool terminate(IOOptionBits options=0) override;
 bool matchPropertyTable(OSDictionary *,SInt32 *) override;
 bool attach(IOService *) override;
 IOWorkLoop *getWorkLoop() const override;
 IOReturn message(UInt32,IOService *,void *arg=nullptr) override;
 void PMstop() override;
 IOReturn setPowerState(unsigned long,IOService *) override;
 unsigned long maxCapabilityForDomainState(IOPMPowerFlags) override;
 unsigned long initialPowerStateForDomainState(IOPMPowerFlags) override;
 IOReturn powerStateWillChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;
 IOReturn powerStateDidChangeTo(IOPMPowerFlags,unsigned long,IOService *) override;
'''
for i in range(xhci_abi.get('base_slots', 168), len(xhci_slots)):
    m = xhci_methods[i]
    xhci_header += f' virtual {m["returns"]} {m["name"]}({m["parameters"]});\n'
xhci_header += f'}};\nstatic_assert(sizeof(AppleUSBXHCI)=={xhci_abi["instance_size"]},"Original controller instance size");\n'
(USB_OUT / 'OriginalUsbXhciABI.h').write_text(xhci_header)
usb_flags = ('-I', str(USB_OUT), '-I', str(USB), '-I', str(KITS))
compile_cpp(USB / 'QcomDwc3.cpp', USB_OUT / 'QcomDwc3.o', usb_flags)
compile_cpp(KITS / 'UsbProbe.cpp', USB_OUT / 'UsbProbe.o', usb_flags)
# usb=4: the kernel's messages on a serial port of the cable, over the polled controller core of QcomXnuUsbDebug.
USB_LOG = DEVICE / 'drivers/QcomXnuUsbDebug'
usb_log_sources = [KITS / 'UsbLog.c', USB_LOG / 'usb/Dwc3.c']
for source_c in usb_log_sources:
    compile_c(source_c, USB_OUT / (source_c.stem + '.o'), extra=('-I', str(USB_LOG)))
usb_raw = (USB_OUT / 'QcomDwc3.o').read_bytes()
usb_found = object_symbols(usb_raw)
usb_bindings = {n: int(v, 16) + slide for n, v in usb_abi['bindings'].items()}
usb_vt = '__ZTV12QcomDwc3Xdci'
usb_entries = object_vtable(usb_raw, usb_found, usb_vt, len(usb_slots))
require(all(usb_entries), f'{usb_vt}: at least the {len(usb_slots)} AppleUSBXDCI entries')
for i, (name, word) in enumerate(usb_entries):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == usb_slots[i][1],
            f'{usb_vt} slot {i} ({name}) signed with the original diversity {usb_slots[i][1]:#x}')
    if '12AppleUSBXDCI' in name:
        require(i not in usb_pure, f'{usb_vt} slot {i} ({name}) implements an abstract original slot')
        require(usb_bindings.setdefault(name, usb_slots[i][0] + slide) == usb_slots[i][0] + slide, f'{name}: one original address')
    elif not name.startswith(('__ZN12QcomDwc3Xdci', '__ZNK12QcomDwc3Xdci')):
        require(i < usb_abi.get('base_slots', 168), f'{usb_vt} slot {i} ({name}) is inherited from IOService')
usb_slot_by_diversity = {d: i for i, (_, d) in enumerate(usb_slots)}
for name in sorted({n for n, _, k in usb_found if k == 1 and '12AppleUSBXDCI' in n} - set(usb_bindings)):
    slot = usb_slot_by_diversity.get(discriminator(name[1:]))
    require(slot is not None and slot not in usb_pure, f'{name}: an original concrete AppleUSBXDCI slot')
    usb_bindings[name] = usb_slots[slot][0] + slide
xhci_bindings = {n: int(v, 16) + slide for n, v in xhci_abi['bindings'].items()}
xhci_vt = '__ZTV12QcomDwc3Xhci'
xhci_entries = object_vtable(usb_raw, usb_found, xhci_vt, len(xhci_slots))
require(all(xhci_entries), f'{xhci_vt}: at least the {len(xhci_slots)} AppleUSBXHCI entries')
for i, (name, word) in enumerate(xhci_entries):
    require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == xhci_slots[i][1],
            f'{xhci_vt} slot {i} ({name}) signed with the original diversity {xhci_slots[i][1]:#x}')
    if '12AppleUSBXHCI' in name:
        require(xhci_bindings.setdefault(name, xhci_slots[i][0] + slide) == xhci_slots[i][0] + slide, f'{name}: one original address')
    elif not name.startswith(('__ZN12QcomDwc3Xhci', '__ZNK12QcomDwc3Xhci')):
        require(i < xhci_abi.get('base_slots', 168), f'{xhci_vt} slot {i} ({name}) is inherited from IOService')
XHCI_BASE = xhci_abi.get('base_slots', 168)
kernel_text = range(*(int(x, 16) for x in xhci_abi['kernel_text'])) if 'kernel_text' in xhci_abi else range(0xfffffe000b000000, 1 << 64)
xhci_io = {i for i, (t, _) in enumerate(xhci_slots[:XHCI_BASE]) if t not in kernel_text and i not in (0, 1, 7)}
for i in sorted(xhci_io):
    require('12AppleUSBXHCI' in xhci_entries[i][0] or 'QcomDwc3Xhci' in xhci_entries[i][0], f'{xhci_vt} slot {i} ({xhci_entries[i][0]}) reaches the original override')
xhci_slot_by_diversity = {d: i for i, (_, d) in enumerate(xhci_slots)}
for name in sorted({n for n, _, k in usb_found if k == 1 and '12AppleUSBXHCI' in n} - set(xhci_bindings)):
    slot = xhci_slot_by_diversity.get(discriminator(name[1:]))
    require(slot is not None, f'{name}: an original concrete AppleUSBXHCI slot')
    xhci_bindings[name] = xhci_slots[slot][0] + slide
usb_bindings.update(xhci_bindings)
USB_DATA = {'__ZN12AppleUSBXDCI10gMetaClassE', '__ZTV12AppleUSBXDCI', '__ZN12AppleUSBXHCI10gMetaClassE', '__ZTV12AppleUSBXHCI'}
usb_text, usb_addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(usb_bindings.items()):
    if name in USB_DATA:
        usb_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        usb_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
        usb_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
(USB_OUT / 'usb-bindings.S').write_text(usb_text)
(USB_OUT / 'usb-addresses.S').write_text(usb_addresses)
for stem in ('usb-bindings', 'usb-addresses'):
    run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', USB_OUT / (stem + '.S'), '-o', USB_OUT / (stem + '.o')])
usb_late = USB_OUT / 'QcomDwc3.late.o'
run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_QcomDwc3.cpp',
     USB_OUT / 'QcomDwc3.o', usb_late])
input_objects += [usb_late, USB_OUT / 'usb-bindings.o', USB_OUT / 'usb-addresses.o', USB_OUT / 'UsbProbe.o'] + \
    [USB_OUT / (source_c.stem + '.o') for source_c in usb_log_sources]

# SoftwareAES (IOAESAccelerator): AppleImage4 starts on /defaults and waits without limit for an
# IOAESAccelerator service, holding IOKit busy and delaying configd/en0/SpringBoard by 240 seconds.
aes_abi_path = DEVICE / f'scripts/software-aes-{BUILD}.json'
aes_src = DEVICE / 'drivers/SoftwareAES/NativeAES.cpp'
require(aes_src.is_file(), f'{aes_src}: missing SoftwareAES source (the kernel would wait for IOAESAccelerator)')
if aes_abi_path.is_file() and aes_src.is_file():
    AES_OUT = board_dir / 'software-aes'
    AES_OUT.mkdir(parents=True, exist_ok=True)
    aes_abi = json.loads(aes_abi_path.read_text())
    require(aes_abi['kernelcache_sha256'] == abi['kernelcache_sha256'], 'AES fixture of the same collection')
    require(int(aes_abi['instance_size'], 16) == 0x120, 'IOAESAccelerator instance size of OriginalAESABI.h')
    compile_cpp(aes_src, AES_OUT / 'NativeAES.o', ('-DNATIVE_AES_DARWIN26=1', '-I', str(aes_src.parent)))
    aes_raw = (AES_OUT / 'NativeAES.o').read_bytes()
    aes_found = object_symbols(aes_raw)
    aes_slots = [(int(t, 16), int(d, 16)) for t, d in aes_abi['slots']]
    aes_pure = int(aes_abi['pure_target'], 16)
    aes_base = aes_abi.get('base_slots', BASE)
    aes_bindings = {n: int(v, 16) + slide for n, v in aes_abi['bindings'].items()}
    aes_vt = '__ZTV9NativeAES'
    aes_family = ('19IOCryptoAccelerator', '16IOAESAccelerator')
    aes_entries = object_vtable(aes_raw, aes_found, aes_vt, len(aes_slots) + 1)
    require(all(aes_entries[:len(aes_slots)]) and not aes_entries[len(aes_slots)], f'{aes_vt}: exactly the {len(aes_slots)} IOAESAccelerator entries')
    aes_own = ('__ZN9NativeAES', '__ZNK9NativeAES')
    for i, (name, word) in enumerate(aes_entries[:len(aes_slots)]):
        require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == aes_slots[i][1],
                f'{aes_vt} slot {i} ({name}) signed with the original diversity {aes_slots[i][1]:#x}')
        if name.startswith(aes_own):
            continue
        if any(c in name for c in aes_family):
            require(aes_slots[i][0] != aes_pure, f'{aes_vt} slot {i}: the abstract original slot is implemented')
            require(aes_bindings.setdefault(name, aes_slots[i][0] + slide) == aes_slots[i][0] + slide,
                    f'{aes_vt} slot {i} ({name}) is the original entry')
        else:
            require(i < aes_base, f'{aes_vt} slot {i} ({name}) is a kernel method within the IOService slots')
    aes_used = {n for n, _, k in aes_found if k == 1 and any(c in n for c in aes_family)}
    require(not (aes_used - set(aes_bindings)), f'AES imports bound to the collection: {sorted(aes_used - set(aes_bindings))}')
    aes_used |= {e[0] for e in aes_entries[:len(aes_slots)] if not e[0].startswith(aes_own) and any(c in e[0] for c in aes_family)}
    aes_text, aes_addresses = '.text\n.p2align 2\n', ''
    for name in sorted(aes_used):
        va = aes_bindings[name]
        if name.endswith('10gMetaClassE') or name.startswith('__ZTV'):
            aes_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
        else:
            aes_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
            aes_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    (AES_OUT / 'aes-bindings.S').write_text(aes_text)
    (AES_OUT / 'aes-addresses.S').write_text(aes_addresses)
    for stem in ('aes-bindings', 'aes-addresses'):
        run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', AES_OUT / (stem + '.S'), '-o', AES_OUT / (stem + '.o')])
    aes_late = AES_OUT / 'NativeAES.late.o'
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_NativeAES.cpp',
         AES_OUT / 'NativeAES.o', aes_late])
    compile_cpp(KITS / 'SoftwareAesProbe.cpp', AES_OUT / 'SoftwareAesProbe.o', ())
    # The serial number macOS, FairPlayIOKit and the Apple Account services read: this board has none, so it is made from the
    # chip ID, through the XNU hook unixnu_dt_property_fallback (iokit-dt-property-miss-report.patch).
    compile_cpp(KITS / 'FairPlayIdentity.cpp', AES_OUT / 'FairPlayIdentity.o', ())
    input_objects += [aes_late, AES_OUT / 'aes-bindings.o', AES_OUT / 'aes-addresses.o', AES_OUT / 'SoftwareAesProbe.o',
                      AES_OUT / 'FairPlayIdentity.o']
    print(f'SoftwareAES (24A446): {len(aes_used)} original bindings, {aes_vt} matches all {len(aes_slots)} diversities')

# macOS: the board's Ethernet controller en0 (ShengEthernet.cpp), an IOEthernetController of the original IONetworkingFamily compiled with
# the macOS SDK's public family headers (after the kernel's own, so only IOKit/network comes from there). Its vtable must be the
# collection's slot for slot (net-ether-<build>.json): every entry signed with the original diversity, every inherited entry bound to
# the original target, every family import bound to the collection's symbol.
if MACOS:
    ETH_OUT = board_dir / 'ethernet'
    ETH_OUT.mkdir(parents=True, exist_ok=True)
    eth_abi = json.loads(Path(__file__).resolve().with_name(f'net-ether-{BUILD}.json').read_text())
    require(eth_abi['kernelcache_sha256'] == abi['kernelcache_sha256'], 'Ethernet fixture of the same collection')
    macsdk = run(['xcrun', '--sdk', 'macosx', '--show-sdk-path'], text=True).strip()
    # The SDK declares IONetworkController's reserved slots 2-5 unused; the shipped family uses them (outputStart,
    # setInputPacketPollingEnable, pollInputPackets, networkInterfaceNotification). Apple's published IONetworkingFamily headers
    # (tag IONetworkingFamily-188, drivers/IONetworkingFamily/network) declare them under __PRIVATE_SPI__, so those come first.
    ionet_include = ETH_OUT / 'include/IOKit'
    ionet_include.mkdir(parents=True, exist_ok=True)
    if not (ionet_include / 'network').exists():
        (ionet_include / 'network').symlink_to(DEVICE / 'drivers/IONetworkingFamily/network')
    # The family's instance sizes as the collection has them: the source asserts the SDK headers give the same.
    compile_cpp(KITS / 'ShengEthernet.cpp', ETH_OUT / 'ShengEthernet.o',
                ('-I', str(ETH_OUT / 'include'), '-idirafter', f'{macsdk}/System/Library/Frameworks/Kernel.framework/Headers',
                 f'-DSHENG_ETHERNET_CONTROLLER_SIZE={eth_abi["instance_size"]}',
                 f'-DSHENG_ETHERNET_INTERFACE_SIZE={eth_abi["interface_instance_size"]}'))
    eth_raw = (ETH_OUT / 'ShengEthernet.o').read_bytes()
    eth_found = object_symbols(eth_raw)
    eth_pure = int(eth_abi['pure_target'], 16)
    eth_bindings = {n: int(v, 16) + slide for n, v in eth_abi['bindings'].items()}
    family = tuple(f'{len(c)}{c}' for c in ('IONetworkController', 'IOEthernetController', 'IONetworkMedium', 'IONetworkInterface',
                                           'IOEthernetInterface', 'IOOutputQueue'))
    eth_used = {n for n, _, k in eth_found if k == 1 and any(c in n for c in family)}

    def family_vtable(cls, base, slots):
        """Check the vtable of cls, a subclass of the family's class base, against base's slots in the collection; the slots cls overrides."""
        vt = f'__ZTV{len(cls)}{cls}'
        own = (f'__ZN{len(cls)}{cls}', f'__ZNK{len(cls)}{cls}')
        entries = object_vtable(eth_raw, eth_found, vt, len(slots) + 1)
        require(all(entries[:len(slots)]) and not entries[len(slots)], f'{vt}: exactly the {len(slots)} {base} entries')
        override_slot = {}
        for i, (name, word) in enumerate(entries[:len(slots)]):
            require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == slots[i][1],
                    f'{vt} slot {i} ({name}) signed with the original diversity {slots[i][1]:#x}')
            if name.startswith(own):
                override_slot[name[len(own[0]) if name.startswith(own[0]) else len(own[1]):]] = i
            elif any(c in name for c in family):
                require(slots[i][0] != eth_pure, f'{vt} slot {i}: the abstract original slot is implemented')
                require(eth_bindings.setdefault(name, slots[i][0] + slide) == slots[i][0] + slide,
                        f'{vt} slot {i} ({name}) is the original entry')
            else:
                # The kernel's own classes (OSObject, IOService): the kernel defines these, the link resolves them.
                require(i < BASE, f'{vt} slot {i} ({name}) is a kernel method within the IOService slots')
        for name in sorted(eth_used - set(eth_bindings)):
            # A qualified call of a base method the family class does not override itself (IOEthernetController::start is
            # IONetworkController's): the original entry of the slot this class overrides with the same method.
            tail = next((name[len(q):] for q in (f'__ZN{len(base)}{base}', f'__ZNK{len(base)}{base}') if name.startswith(q)), None)
            if tail in override_slot:
                eth_bindings[name] = slots[override_slot[tail]][0] + slide
        eth_used.update(e[0] for e in entries[:len(slots)] if not e[0].startswith(own) and any(c in e[0] for c in family))
        return vt

    eth_slots = [(int(t, 16), int(d, 16)) for t, d in eth_abi['slots']]
    interface_slots = [(int(t, 16), int(d, 16)) for t, d in eth_abi['interface_slots']]
    eth_vt = family_vtable('ShengEthernet', 'IOEthernetController', eth_slots)
    interface_vt = family_vtable('ShengWifiInterface', 'IOEthernetInterface', interface_slots)
    for name in sorted(eth_used - set(eth_bindings)):
        require(False, f'{name}: bound to the collection')
    eth_text, eth_addresses = '.text\n.p2align 2\n', ''
    for name in sorted(eth_used):
        va = eth_bindings[name]
        if name.endswith('10gMetaClassE') or name.startswith('__ZTV'):
            eth_addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
        else:
            eth_addresses += f'.globl {name}.original\n.set {name}.original, {va:#x}\n'
            eth_text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
    (ETH_OUT / 'eth-bindings.S').write_text(eth_text)
    (ETH_OUT / 'eth-addresses.S').write_text(eth_addresses)
    for stem in ('eth-bindings', 'eth-addresses'):
        run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', ETH_OUT / (stem + '.S'), '-o', ETH_OUT / (stem + '.o')])
    eth_late = ETH_OUT / 'ShengEthernet.late.o'
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', '--globalize-symbol=__GLOBAL__sub_I_ShengEthernet.cpp',
         ETH_OUT / 'ShengEthernet.o', eth_late])
    # Its start, at the kernel's call after the network start-up.
    compile_cpp(KITS / 'LiuqinEthernet.cpp', ETH_OUT / 'LiuqinEthernet.o')
    input_objects += [eth_late, ETH_OUT / 'eth-bindings.o', ETH_OUT / 'eth-addresses.o', ETH_OUT / 'LiuqinEthernet.o']
    print(f'Ethernet: {len(eth_used)} original bindings, {eth_vt} matches the original {len(eth_slots)} diversities, '
          f'{interface_vt} the {len(interface_slots)} of IOEthernetInterface')
# QCA6490 Wi-Fi: SM8475 PCIe0 bring-up, Linux's ath11k over MHI (build-liuqin-ath11k.py, the step before this one) and the network
# side, which on macOS is carried by en0 above.
wifi_build = ROOT / 'build/liuqin-wifi'
wifi_shared = DEVICE / '.cache/liuqin-wifi/Ath12kWifi'
wifi_linked = wifi_build / 'LiuqinAth11k-linked.o'
wifi_sources = []
if MACOS:
    require(wifi_linked.is_file() and (wifi_shared / 'include/nw_abi.h').is_file(), 'Wi-Fi driver: run build-liuqin-ath11k.py first')
    wifi_flags = ('-Os', '-I', str(wifi_build), '-I', str(wifi_shared / 'include'), '-I', str(ROOT / 'kits/ArmSmmu4K'), '-I', str(KITS))
    compile_cpp(DEVICE / 'drivers/LiuqinWifi/LiuqinWifiPlatform.cpp', board_dir / 'LiuqinWifiPlatform.o', wifi_flags)
    compile_cpp(DEVICE / 'drivers/LiuqinWifi/WifiControlSocket.cpp', board_dir / 'WifiControlSocket.o', wifi_flags)
    compile_cpp(KITS / 'WifiNet.cpp', board_dir / 'WifiNet.o', wifi_flags)
    require(all(name != '__GLOBAL__sub_I_WifiNet.cpp' for name, _, _ in object_symbols((board_dir / 'WifiNet.o').read_bytes())),
            'WifiNet.cpp has static constructors that nothing runs')
    compile_cpp(KITS / 'WifiAwdl.cpp', board_dir / 'WifiAwdl.o', wifi_flags)
    input_objects += [board_dir / 'LiuqinWifiPlatform.o', board_dir / 'WifiControlSocket.o', board_dir / 'WifiNet.o', board_dir / 'WifiAwdl.o',
                      wifi_linked]
    wifi_sources = [KITS / 'ShengEthernet.cpp', KITS / 'LiuqinEthernet.cpp', KITS / 'WifiNet.cpp', KITS / 'WifiScan.h',
                    *[KITS / name for name in ('WifiAwdl.cpp', 'WifiAwdl.h', 'WifiAwdlCore.h', 'WifiAwdlIoucRing.h')],
                    *sorted((DEVICE / 'drivers/LiuqinWifi/ath11k/awdl').iterdir()),
                    DEVICE / 'drivers/LiuqinWifi/LiuqinWifiPlatform.cpp', DEVICE / 'drivers/LiuqinWifi/WifiControlSocket.cpp',
                    DEVICE / 'drivers/LiuqinWifi/ath11k/PongAth11k.c',
                    wifi_build / 'PongWifiInputs.h', wifi_linked]
    print('Wi-Fi (liuqin QCA6490): LiuqinWifiPlatform + WifiNet + WifiAwdl + LiuqinAth11k-linked.o')
camera_sources = []
CAM_SRC = DEVICE / 'drivers/QcomCamera'
if MACOS and (CAM_SRC / 'include/QcomCamPipeline.h').is_file():
    import importlib.util as _ilu
    cam_out = board_dir / 'liuqin-camera'
    cam_out.mkdir(parents=True, exist_ok=True)
    cam_c_out = run([sys.executable, DEVICE / 'scripts/build-qcom-camera.py', CAM_SRC, cam_out / 'c', '--tree', ROOT], text=True)
    cam_objs = [Path(line.split(' ', 1)[1]) for line in cam_c_out.splitlines() if line.startswith('OBJ ')]
    cam_flags = ('-I', str(CAM_SRC / 'include'), '-I', str(CAM_SRC / 'kernel'), '-I', str(KITS), '-DXNU_TARGET_OS_OSX=1', '-mgeneral-regs-only', '-Oz')
    compile_cpp(CAM_SRC / 'kernel/QcomCameraDarwin.cpp', cam_out / 'QcomCameraDarwin.o', cam_flags)
    compile_cpp(KITS / 'LiuqinCameraProbe.cpp', cam_out / 'LiuqinCameraProbe.o', cam_flags)
    compile_cpp(KITS / 'LiuqinCameraRaw.cpp', cam_out / 'LiuqinCameraRaw.o', cam_flags)
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
         '--globalize-symbol=__GLOBAL__sub_I_LiuqinCameraRaw.cpp',
         cam_out / 'LiuqinCameraRaw.o', cam_out / 'LiuqinCameraRaw.late.o'])
    cam_objs += [cam_out / 'QcomCameraDarwin.o', cam_out / 'LiuqinCameraProbe.o', cam_out / 'LiuqinCameraRaw.late.o']
    _uvc_spec = _ilu.spec_from_file_location('build_sheng_uvc', DEVICE / 'scripts/build-sheng-uvc.py')
    _uvc_mod = _ilu.module_from_spec(_uvc_spec)
    _uvc_spec.loader.exec_module(_uvc_mod)
    cam_objs += _uvc_mod.build_virtual_uvc(
        DEVICE, ROOT, CAM_SRC, abi['kernelcache_sha256'],
        lambda s, d, extra: compile_cpp(s, d, tuple(extra) + ('-DXNU_TARGET_OS_OSX=1', '-mgeneral-regs-only')),
        TRIPLE, sdk, llvm, slide, object_symbols, object_vtable, discriminator, require,
    )
    input_objects += cam_objs
    camera_sources = [KITS / 'LiuqinCameraProbe.cpp', KITS / 'LiuqinCameraRaw.cpp', KITS / 'ShengVirtualUvc.cpp',
                      KITS / 'ShengUvcProto.h', CAM_SRC / 'include/Sm8475CameraABI.h',
                      DEVICE / 'scripts/usb-uvc-26C5035r.json', CAM_SRC / 'kernel/QcomCameraDarwin.cpp',
                      CAM_SRC / 'kernel/QcomCameraDarwin.h', CAM_SRC / 'src/QcomCamHw.c', CAM_SRC / 'src/QcomCamIsp.c']
    print(f'Camera (liuqin SM8475): Front IMX596 + Rear S5KJN1 + Virtual UVC 1.1 ({len(cam_objs)} objects)')
# The side-mounted FPC1264 fingerprint sensor (liuqin): power rail, reset/IRQ and QTEE fpcliu TA channel.
FINGERPRINT_OUT = board_dir / 'fingerprint'
FINGERPRINT_OUT.mkdir(parents=True, exist_ok=True)
compile_cpp(KITS / 'FingerprintProbe.cpp', FINGERPRINT_OUT / 'FingerprintProbe.o', ('-Oz',))
input_objects.append(FINGERPRINT_OUT / 'FingerprintProbe.o')
fingerprint_sources = [KITS / 'FingerprintProbe.cpp', KITS / 'ShengFingerprint.h', KITS / 'QcomTeeWire.h',
                       KITS / 'QcomTeeMsg.h', KITS / 'QcomScm.h', KITS / 'ShengScm.h', KITS / 'ShengRpmb.h',
                       KITS / 'ShengDevauth.h', KITS / 'TouchBoard.h', KITS / 'QcomRpmh.h', KITS / 'QcomRpmh.c',
                       KITS / 'AppsSmmuLock.h']
print('Fingerprint (liuqin SM8475): FPC1264 + QTEE fpcliu TA (1 object)')
# macOS: the video processor. The iris driver (UniXNU/QcomIris, pinned and patched for this chip's VPU 2.0 by liuqin_video_sources.py), its
# platform in drivers/LiuqinVideo, and VideoToolbox's paravirtualized codecs over it, whose classes are registered late. ArmSmmu4K comes from
# the GPU's archive.
video_sources = []
if MACOS:
    sys.path.insert(0, str(DEVICE / 'scripts'))
    import liuqin_video_sources
    IRIS = liuqin_video_sources.prepare()
    VIDEO, VIDEO_OUT = DEVICE / 'drivers/LiuqinVideo', board_dir / 'liuqin-video'
    VIDEO_OUT.mkdir(parents=True, exist_ok=True)
    # -Os: the kernel's own text has little room left. Linux' buffer sizes leave parameters unused.
    video_flags = ('-Os', '-Wno-unused-parameter', *liuqin_video_sources.DEFINES, '-I', str(VIDEO), *liuqin_video_sources.include_flags(IRIS),
                   '-I', str(IRIS / 'src'), '-I', str(ROOT / 'kits/ArmSmmu4K'))
    for src in (*sorted((IRIS / 'src').glob('*.c')), IRIS / liuqin_video_sources.LINUX_IRIS / 'iris_vpu_buffer.c',
                VIDEO / 'LiuqinVideoCc.c', VIDEO / 'LiuqinVideoSmmu.c'):
        compile_c(src, VIDEO_OUT / (src.stem + '.o'), extra=video_flags)
        input_objects.append(VIDEO_OUT / (src.stem + '.o'))
    for src in (VIDEO / 'LiuqinVideo.cpp', VIDEO / 'LiuqinVideoToolbox.cpp', IRIS / 'kernel/IrisMedia.cpp', IRIS / 'kernel/VtHost.cpp',
                IRIS / 'kernel/VtParavirt.cpp'):
        built = VIDEO_OUT / (src.stem + '.o')
        compile_cpp(src, built, video_flags + ('-I', str(KITS)))
        constructors = f'__GLOBAL__sub_I_{src.name}'
        if src.stem == 'VtParavirt':
            run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func', f'--globalize-symbol={constructors}', built,
                 VIDEO_OUT / 'VtParavirt.late.o'])
            built = VIDEO_OUT / 'VtParavirt.late.o'
        else:
            require(all(name != constructors for name, _, _ in object_symbols(built.read_bytes())),
                    f'{src.name} has static constructors that nothing runs')
        input_objects.append(built)
    video_sources = [*sorted(p for p in VIDEO.iterdir() if p.suffix in ('.c', '.cpp', '.h')), *liuqin_video_sources.source_files(IRIS),
                     DEVICE / 'scripts/liuqin_video_sources.py']
    print('Video (liuqin VPU 2.0): LiuqinVideo + QcomIris + VideoToolbox host')
# macOS: the display on a dock (DisplayPort over the USB-C connector) as a second IOMobileFramebufferLegacy (/arm-io/dispext0, boot
# argument dp=3), from UniXNU-sheng with its build step.
if MACOS:
    # Shares OriginalLegacyFramebufferABI.h and original-bindings.o with NativeLegacyDisplay; verify exact PAC vtable match.
    ext_obj = OUT / 'ShengExternalDisplay.o'
    compile_cpp(KITS / 'ShengExternalDisplay.cpp', ext_obj,
                ('-Oz', '-I', str(OUT), '-I', str(ROOT / 'drivers/GopFramebuffer'), '-I', str(KITS)))
    ext_raw = ext_obj.read_bytes()
    ext_found = object_symbols(ext_raw)
    ext_vt = '__ZTV20ShengExternalDisplay'
    ext_own = ('__ZN20ShengExternalDisplay', '__ZNK20ShengExternalDisplay')
    ext_entries = object_vtable(ext_raw, ext_found, ext_vt, len(slots) + 1)
    require(all(ext_entries[:len(slots)]) and not ext_entries[len(slots)],
            f'{ext_vt}: exact {len(slots)}-entry IOMobileFramebufferLegacy vtable')
    ext_owned = []
    for i, (name, word) in enumerate(ext_entries[:len(slots)]):
        require(word >> 63 and word >> 48 & 1 and word >> 49 & 3 == 0 and (word >> 32) & 0xffff == slots[i][1],
                f'{ext_vt} slot {i} ({name}) signed with IA, address diversity and original diversity {slots[i][1]:#x}')
        if name.startswith(ext_own):
            ext_owned.append(i)
        elif '25IOMobileFramebufferLegacy' in name:
            require(i not in pure, f'{ext_vt}: unresolved abstract target at slot {i}')
            require(bindings.setdefault(name, slots[i][0] + slide) == slots[i][0] + slide,
                    f'{ext_vt} slot {i} ({name}) one original address per name')
        else:
            require(i < BASE and slots[i][0] not in legacy_family,
                    f'{ext_vt} slot {i} ({name}) inherited unchanged by original family')
    require(pure <= set(ext_owned), f'{ext_vt}: every original abstract slot is implemented')
    ext_undef = {n for n, _, k in ext_found if k == 1 and 'IOMobileFramebufferLegacy' in n}
    require(ext_undef <= set(bindings),
            f'{ext_vt}: every original-class import is bound: ' + ', '.join(sorted(ext_undef - set(bindings))))
    ext_late = OUT / 'ShengExternalDisplay.late.o'
    run([llvm / 'llvm-objcopy', '--remove-section=__DATA,__mod_init_func',
         '--globalize-symbol=__GLOBAL__sub_I_ShengExternalDisplay.cpp', ext_obj, ext_late])
    input_objects.append(ext_late)
    print(f'ExternalDisplay: {len(ext_owned)} owned, {ext_vt} matches all {len(slots)} original diversities')
# The stubs shared by both subclasses, after both were read: a method one of them overrides and the other inherits is bound too.
asm = OUT / 'original-bindings.S'
# Absolute symbols get no fixup: a pointer to one is neither signed nor moved. Every original function is therefore reached through
# an owned stub in kernel text (the vtable signs and moves it like any native code), whose branch lands on the original. Data
# symbols are reached through GOT entries, which keep their absolute value.
DATA = {'__ZN25IOMobileFramebufferLegacy10gMetaClassE', '__ZTV25IOMobileFramebufferLegacy'}
text, addresses = '.text\n.p2align 2\n', ''
for name, va in sorted(bindings.items()):
    target = f'{va:#x}'
    if name in DATA:
        # Reached through GOT entries: plain pointers that the emitter does not move.
        addresses += f'.globl {name}\n.set {name}, {va:#x}\n'
    else:
        # The absolute target lives in the other object, so the branch stays a relocation the linker resolves.
        addresses += f'.globl {name}.original\n.set {name}.original, {target}\n'
        text += f'.globl {name}\n{name}:\n bti c\n b {name}.original\n'
asm.write_text(text)
(OUT / 'original-addresses.S').write_text(addresses)
run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', asm, '-o', OUT / 'original-bindings.o'])
run(['xcrun', 'clang', '-target', TRIPLE, '-isysroot', sdk, '-c', OUT / 'original-addresses.S', '-o', OUT / 'original-addresses.o'])
print(f'Board drivers (liuqin): {len(board_objects)} objects + USB OTG ({len(usb_bindings)} XDCI/XHCI bindings)')

# Archive owned GOP framebuffer + AppleKeyStoreState + Stage 4A input/backlight/cpufreq objects.
archive = OUT / 'libNativeLegacyDisplay.late.a'
archive.unlink(missing_ok=True)
run(['xcrun', 'ar', 'rcs', archive, late, OUT / 'original-bindings.o', OUT / 'original-addresses.o',
     OUT / 'LegacyDisplayProbe.o', OUT / 'LegacyDisplaySupport27.o', gop_late,
     OUT / 'KeyStoreProbe.o', keyevents_late, *input_objects])
sources = [
    ROOT / 'drivers/GopFramebuffer/NativeLegacyDisplay.cpp',
    ROOT / 'drivers/GopFramebuffer/NativeLegacyRequest.h',
    ROOT / 'drivers/GopFramebuffer/NativeGOPPresenter.cpp',
    ROOT / 'drivers/GopFramebuffer/NativeGOPWire.h',
    ROOT / 'drivers/GopFramebuffer/NativeHalfCodes.h',
    source,
    ROOT / 'scripts' / ABI_PATH.name,
    keystore_source,
    KITS / 'AksDiagExport.h',
    ROOT / 'drivers/AppleKeyStoreState/NativeKeyStoreEvents.cpp',
    hid_abi_path,
    hid_probe,
    KITS / 'CpuFreqProbe.cpp',
    KITS / 'CpuLevelPolicy.h',
    KITS / 'MemorySpeed.cpp',
    KITS / 'MemoryVote.h',
    KITS / 'BacklightProbe.cpp',
    KITS / 'DisplayTimingProbe.cpp',
    KITS / 'BoardClock.cpp',
    KITS / 'BoardClock.h',
    KITS / 'BootScreen.c', BOOT_SCREEN / 'BootScreen.h', BOOT_SCREEN / 'BootScreenArt.h',
    KITS / 'AdspProbe.cpp',
    KITS / 'SlpiProbe.cpp',
    KITS / 'SlpiStd.h',
    KITS / 'AdspFirmware.c',
    KITS / 'CrashReportLog.c',
    KITS / 'CrashReportText.h',
    KITS / 'CpuLog.c',
    KITS / 'LoginLog.c',
    KITS / 'LoginFirst.c',
    KITS / 'BatteryProbe.cpp',
    *(KITS / name for name in sorted(set(sum(battery_sources.values(), ())))),
    KITS / 'ShengBattery.cpp',
    *[KITS / name for name in ('ShengDp.cpp', 'ShengDp.h', 'ShengDpCore.h', 'ShengQmpDpTables.h', 'LiuqinQmpDpTables.h',
                               'LiuqinExtVblank.cpp', 'LiuqinExtVblank.h', 'LiuqinPanelRate.cpp', 'LiuqinPanelRate.h', 'ShengExternalDisplay.cpp', 'ExternalFrames.h') if MACOS],
    KITS / 'LiuqinStatus.cpp',
    KITS / 'LiuqinStatus.h',
    KITS / 'SoftwareAesProbe.cpp', aes_src, aes_src.with_name('OriginalAESABI.h'),
    KITS / 'FairPlayIdentity.cpp', KITS / 'FairPlayIdentity.h',
    KITS / 'AudioProbe.cpp',
    KITS / 'ShengAudioService.cpp',
    KITS / 'ShengAudioAbi.h',
    KITS / 'ShengGpr.c',
    KITS / 'ShengGpr.h',
    KITS / 'ShengAudioReach.c',
    KITS / 'ShengAudioReach.h',
    KITS / 'LiuqinCs35l41.c',
    KITS / 'LiuqinCs35l41.h',
    KITS / 'LiuqinScmLock.c',
    DEVICE / 'scripts/gen-liuqin-weak-defaults.py',
    KITS / 'BootLog.c',
    KITS / 'BootDiagExport.c',
    KITS / 'AppleARMBacklight.cpp',
    KITS / 'UsbProbe.cpp',
    KITS / 'UsbLog.h',
    KITS / 'UsbLogSession.h',
    *usb_log_sources,
    USB_LOG / 'usb/Dwc3.h',
    USB_LOG / 'usb/Dwc3Regs.h',
    KITS / 'GeniI2c.c',
    KITS / 'GeniI2c.h',
    KITS / 'LiuqinKeyboard.cpp',
    KITS / 'LiuqinKeyboardFrame.h',
    KITS / 'KeyboardCover.cpp',
    KITS / 'LiuqinPen.cpp',
    KITS / 'LiuqinPen.h',
    KITS / 'Wn8030.c',
    KITS / 'Wn8030.h',
    USB / 'QcomDwc3.cpp',
    USB / 'QcomEusb2Phy.h',
    USB / 'QcomUcsi.h',
    USB / 'PortRole.h',
    usb_abi_path,
    xhci_abi_path,
    csot_fw,
    tm_fw,
    *wifi_sources,
    *camera_sources,
    *fingerprint_sources,
    *video_sources,
]


def source_name(path):
    try:
        return str(path.relative_to(ROOT))
    except ValueError:
        return str(path)


(OUT / 'build-report.json').write_text(json.dumps(dict(
    source_sha256={source_name(p): sha(p) for p in sources},
    generated_abi_sha256=sha(OUT / 'OriginalLegacyFramebufferABI.h'),
    kernelcache_sha256=abi['kernelcache_sha256'],
    compiled_object_sha256=sha(obj),
    archive_sha256=sha(archive),
    battery_revisions=battery_revisions,
    bindings={n: hex(v) for n, v in bindings.items()},
    virtual_entries=len(slots),
    owned_entries=owned,
    inherited_native_entries=native,
    original_bindings='fixed-collection-addresses',
    original_instructions_modified=False), indent=2) + '\n')
print(f'Built liuqin owned Legacy GOP backend on {BUILD}: {len(owned)} owned, {len(native)} native, {len(bindings)} original bindings')
