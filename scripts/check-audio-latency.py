#!/usr/bin/env python3
"""Host check of hal/ShengAudioPlugIn.c: the device reports the write-ahead as its safety offset and no latency of its own.

The device's time stamps are the play position (ShengAudioAbi.h: sample time t is the frame the DSP plays at host time anchor + t),
so kAudioDevicePropertyLatency must be 0; reporting lead_frames there as well made clients that subtract the device latency from
the time stamps place the sound 300 ms before the picture."""
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MAIN = r"""
#include "ShengAudioPlugIn.c"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
static UInt32 property(AudioObjectPropertySelector selector, AudioObjectPropertyScope scope) {
    const AudioObjectPropertyAddress a = {selector, scope, kAudioObjectPropertyElementMain};
    UInt32 v = 0xdeadbeef, size = 0;
    assert(!GetPropertyData(NULL, kDevice, 0, &a, 0, NULL, sizeof v, &size, &v) && size == sizeof v);
    return v;
}
int main(void) {
    ShengAudioControl *control = calloc(1, 4096);   // the control page, with the diagnostics behind it
    control->lead_frames = 30 * SHENG_AUDIO_PERIOD_FRAMES;   // 14400 frames, the published lead on the tablet
    gControl = control;
    for (int i = 0; i < 2; ++i) {
        const AudioObjectPropertyScope scope = i ? kAudioObjectPropertyScopeOutput : kAudioObjectPropertyScopeInput;
        assert(property(kAudioDevicePropertyLatency, scope) == 0);
        assert(property(kAudioDevicePropertySafetyOffset, scope) ==
               control->lead_frames + 2 * SHENG_AUDIO_PERIOD_FRAMES);
    }
    gControl = NULL;
    assert(property(kAudioDevicePropertyLatency, kAudioObjectPropertyScopeOutput) == 0);
    puts("audio latency: PASS (latency 0, safety offset lead + 2 periods)");
    free(control);
    return 0;
}
"""
with tempfile.TemporaryDirectory() as folder:
    source, binary = Path(folder, 'main.c'), Path(folder, 't')
    source.write_text(MAIN)
    subprocess.run(['xcrun', 'clang', '-Wall', '-Wextra', '-Werror', '-Wno-newline-eof', '-I', str(ROOT / 'hal'), '-I', str(ROOT / 'package'),
                    '-framework', 'CoreFoundation', '-framework', 'IOKit', '-framework', 'CoreAudio', str(source), '-o', str(binary)], check=True)
    subprocess.run([str(binary)], check=True)
