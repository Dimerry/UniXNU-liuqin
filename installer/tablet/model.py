# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Which Xiaomi Pad 6 Pro this is, and whether an installer has a macOS for it.

Three things differ between the tablets. The memory is built into the firmware and the kernel's window, so a pack has a build for each size it
is for. The panel has its own firmware for the touch controller, which the installer puts in (bootimage.py). The storage is only shared out
differently. Nothing is guessed: a size or a panel that is not known here is no tablet to write to."""
import re
from pathlib import Path

GIB = 1 << 30
# The panel's name as the bootloader gives it -> the number of its touch firmware (touch-fw= of the kernel), and what people call it.
PANELS = {'m81_42_02_0b': (0, '华星屏'), 'm81_36_02_0a': (1, '天马屏')}
PLACES = ('/proc/cmdline', '/proc/device-tree/chosen/bootargs', '/proc/device-tree/chosen/liuqin,abl-bootargs', '/proc/device-tree/chosen/liuqin,abl-bootconfig')
OWN = (12, 256, 0)      # the project's own tablet; every other one was adapted by contributors
BEFORE = dict(memory=[12], touch=[0])      # what an installer is for that does not say it


def said(places=PLACES):
    """What the bootloader said: on the command line, in the device tree behind the installer's own line, or put there by the start page."""
    text = b''
    for place in places:
        try:
            text += Path(place).read_bytes() + b'\0'
        except OSError:
            continue
    return text.replace(b'\0', b' ').decode('utf-8', 'replace')


class Model:
    def __init__(self, memory, storage, text):
        """MEMORY and STORAGE in bytes, as Linux sees them; TEXT is what said() gives."""
        # Linux has some less than there is: 14.0 GiB of 16 in the installer (issue #40).
        self.memory = next((size for size, least in ((8, 6), (12, 10), (16, 13)) if least * GIB < memory <= size * GIB), None)
        self.seen = memory
        self.storage = min((64, 128, 256, 512, 1024), key=lambda size: abs(size * 10 ** 9 - storage))
        found = re.search(r'dsi_display0\s*=\s*"?([^\s":]+)', text)      # such as qcom,mdss_dsi_m81_42_02_0b_dualdsi_dsc_lcd_video:
        self.panel = next((name for name in PANELS if name in found[1]), found[1]) if found else ''
        self.touch = PANELS[self.panel][0] if self.panel in PANELS else None

    def __str__(self):
        memory = f'{self.memory} GB 内存' if self.memory else f'{self.seen / GIB:.1f} GB 内存（没见过）'
        panel = PANELS[self.panel][1] if self.panel in PANELS else f'没见过的屏幕 {self.panel}' if self.panel else \
            next(name for number, name in PANELS.values() if number == self.touch) if self.touch is not None else '屏幕型号读不到'
        return f'{memory}、{self.storage} GB 存储、{panel}'

    @property
    def community(self):
        return (self.memory, self.storage, self.touch) != OWN

    def lacks(self, models):
        """Why an installer for MODELS, {memory: sizes, touch: panels}, has nothing for this tablet; '' if it has."""
        if self.memory not in models['memory']:
            return '里面没有适合这种内存的版本'
        if self.touch not in models['touch']:
            return '里面没有适合这种屏幕的版本' if self.panel else '读不到屏幕型号，没法确定该装哪一种'
        return ''
