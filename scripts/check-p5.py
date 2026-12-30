#!/usr/bin/env python3
"""Host regressions for actual P5 time accounting and dynamic viewport/scissor commands."""
from pathlib import Path
import subprocess
import sys
import tempfile

root = Path(__file__).resolve().parents[1]
metal = root / 'userland/metal'
backend = metal / 'backend'
driver = metal / 'driver'
def section(path, first, last):
    text = path.read_text()
    start = text.index(first)
    return text[start:text.index(last, start)]

code = r"""
#include <algorithm>
#include <cassert>
#include <cstring>
#include <mach/mach_time.h>
#include <os/log.h>
#include "gpu_abi.h"
#include "screen_rows.h"
namespace adreno {
struct Device {};
struct Allocation { void *contents; };
uint64_t hostTime(Device *, uint64_t t) { return t; }
"""
code += section(backend/'device.cc', 'uint64_t gpuDurationNs(', 'uint64_t hostTime(')
code += section(backend/'screen.cc', 'struct FrameRecord {', 'struct Screen {')
code += r"""
void clocks() {
    assert(gpuDurationNs(100,19300)==1000000);
    assert(!gpuDurationNs(0,1) && !gpuDurationNs(42,5) && !gpuDurationNs(1,UINT64_MAX));
    FrameRecord r{};
    FrameStats s;
    auto run = [&](uint64_t a, uint64_t b) {
        r.start=a; r.end=b;
        s.sample(nullptr, {&r}, 0, 5000, 6000, 100000000, false);
    };
    run(0,0); run(1,19201); run(25000,24000); run(100000001,100019201); run(9000,28200);
    assert(s.invalid==4 && s.missing==1 && s.early==1 && s.reversed==1 && s.future==1);
    assert(s.count==1 && s.gpuCount==3 && s.gpu==3000000 && s.wall > s.prepare);
    assert(s.wallLate==5 && s.late==1);
}
}
using NSUInteger = unsigned long;
struct MTLViewport { double originX,originY,width,height,znear,zfar; };
struct MTLScissorRect { NSUInteger x,y,width,height; };
struct VkViewport { float x,y,w,h,z,f; };
struct VkRect2D { struct {int32_t x,y;} offset; struct {uint32_t width,height;} extent; };
struct Pass { unsigned width(){return 200;} unsigned height(){return 100;} };
struct Draws {
    Pass _pass;
    struct { unsigned reusedStates=0; } _part;
    VkViewport _singleViewport{};
    VkRect2D _viewportBounds{}, _scissor{}, _scissors[16]{};
    unsigned _commands=0, _viewports=0, _scissorsSet=0, views=0, clips=0;
    void vkCmdSetViewportWithCount(unsigned,unsigned,VkViewport*) {++views;}
    void vkCmdSetScissorWithCount(unsigned,unsigned,VkRect2D*) {++clips;}
    void setViewports(const MTLViewport *, NSUInteger);
    void setScissors(const MTLScissorRect *, NSUInteger);
    void applyScissors();
    VkRect2D coverage(bool _filled, bool triangles);
};
"""
code += section(driver/'RenderPass.mm', 'VkRect2D join(', 'bool RenderPass::make(')
code += section(driver/'Draws.mm', 'void Draws::setViewports(', 'void Draws::setCullMode(')
code += 'VkRect2D Draws::coverage(bool _filled, bool triangles) {\n    VkRect2D coverage = _scissor;\n'
code += section(driver/'Draws.mm','    if (_filled && triangles', '    ++_part.drawGroups;')
code += r"""
    return coverage;
}
int main() {
    adreno::clocks();
    Draws d;
    MTLViewport v[2]={{10,10,20,20,0,1},{100,40,50,50,0,1}};
    MTLScissorRect s[2]={{100,40,40,40},{0,0,50,50}};
    d.setViewports(v,1); d.setViewports(v,1);
    d.setScissors(s,1); d.setScissors(s,1);
    assert(d.views==1 && d.clips==2 && d._part.reusedStates==2);
    assert(!d.coverage(true,true).extent.width && d.coverage(false,true).extent.width==40);
    d.setScissors(&s[1],1);
    assert(d.coverage(true,true).extent.width==22 && d.coverage(true,false).extent.width==50);
    v[0].originX+=1e-9; // rounds to the same float, must invalidate the integral bounds
    d.setViewports(v,1);
    assert(d.views==1 && d.coverage(true,true).extent.width==50);
    d.setViewports(v,2); d.setScissors(s,2); d.setViewports(v,1);
    assert(d.views==3 && d.clips==6 && d._scissor.offset.x==100);
}
"""
with tempfile.TemporaryDirectory() as tmp:
    directory = Path(tmp)
    source = directory/'test.cc'
    source.write_text(code)
    binary = directory/'test'
    subprocess.run(['clang++','-std=c++20','-Wall','-Werror','-I',backend,'-I',root/'drivers/LiuqinGpu/core',
                    source,'-o',binary],check=True)
    subprocess.run([binary],check=True)
    log = directory/'test.log'
    log.write_text('liuqin-frame n=0 invalid=120 late=0 turn_copy_us=0\n'
                   'liuqin-wall n=120 late=72 total_us=9300 gpu_n=100 turn_total_ns=190000000\n'
                   'liuqin-compose n=120 avg_us=9123 late=62\n'
                   'liuqin-draw n=120 groups=537 reused_states=38\n')
    result = subprocess.check_output([sys.executable,root/'scripts/summarize-composition.py',
                                      '--allow-unpaired',log],text=True)
    for marker in ['unknown','raw_turn_us=1900.0','avg_us=9123.0','reused_states=38']:
        assert marker in result, result
    assert 'turn_copy_us=' not in result
print('P5 clocks, clip bounds, dynamic state and unpaired summaries: PASS')
