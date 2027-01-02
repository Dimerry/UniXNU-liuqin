#!/usr/bin/env python3
"""Host checks of the menu bar app's readings: package/LiuqinStatus.h, and that status/profile.json5 names only what a driver publishes."""
import os
import re
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
MAIN = r"""
#include <stdio.h>
#include "LiuqinStatus.h"
#include "NextStart.h"
static int failed, checks;
#define CHECK(x) do { ++checks; if (!(x)) { ++failed; printf("FAIL: line %d: %s\n", __LINE__, #x); } } while (0)
/* The power chip's memory, which can break off: the write number `last` and all after it are lost. */
static unsigned char cells[2];
static int writes, last;
static int get(void *c, unsigned char cell, unsigned char *value) { (void)c; *value = cells[cell - NS_CELL]; return 0; }
static int put(void *c, unsigned char cell, unsigned char value) { (void)c; if (++writes < last) cells[cell - NS_CELL] = value; return 0; }
static int broken(void *c, unsigned char cell, unsigned char *value) { (void)c; (void)cell; (void)value; return 1; }
static void next_start(void) {
    const struct ns_cells c = {get, put, 0}, deaf = {broken, put, 0};
    last = 99;
    CHECK(ns_get(&c) == NS_NONE && ns_take(&c) == NS_NONE);
    CHECK(!ns_set(&c, NS_SETUP) && cells[0] == 3 && cells[1] == 0xfc && ns_get(&c) == NS_SETUP);
    CHECK(!ns_set(&c, NS_SETUP) && ns_take(&c) == NS_SETUP && !cells[0] && !cells[1] && ns_take(&c) == NS_NONE);
    CHECK(ns_set(&c, 4) == -1 && ns_set(&c, 0xff) == -1 && !cells[0] && !cells[1]);
    /* somebody else's bytes are no request and stay as they are */
    static const unsigned char other[][2] = {{3, 3}, {0xff, 0xff}, {7, 0xf8}, {0, 1}, {1, 0}, {0xff, 0}};
    for (unsigned i = 0; i < sizeof other / 2; ++i) {
        cells[0] = other[i][0]; cells[1] = other[i][1];
        CHECK(ns_get(&c) == -1 && ns_set(&c, NS_SETUP) == -1 && ns_set(&c, NS_NONE) == -1 && ns_take(&c) == NS_NONE);
        CHECK(cells[0] == other[i][0] && cells[1] == other[i][1]);
    }
    /* cut short anywhere: the old request, the new one or none, and the next try works */
    for (int from = NS_NONE; from <= NS_MOST; ++from)
        for (int to = NS_NONE; to <= NS_MOST; ++to)
            for (last = 1; last < 4; ++last) {
                cells[0] = (unsigned char)from; cells[1] = from ? (unsigned char)~from : 0; writes = 0;
                ns_set(&c, to);
                const int got = ns_get(&c), keep = last;
                CHECK(got == from || got == to || got == NS_NONE);
                last = 99;
                CHECK(!ns_set(&c, NS_SETUP) && ns_take(&c) == NS_SETUP);
                last = keep;
            }
    cells[0] = 3; cells[1] = 0xfc; last = 0;   /* one that cannot be taken back is not followed */
    CHECK(ns_take(&c) == NS_NONE);
    CHECK(ns_get(&deaf) == -2 && ns_take(&deaf) == NS_NONE && ns_set(&deaf, NS_SETUP) == -2);
}
int main(void) {
    next_start();
    /* start 11, music playing: 4.8 V x 1.6 A in, 383 mA out of the battery at 4.172 V */
    struct lq_power p = lq_power_flow(1, 4800, 1603, 4172, -383);
    CHECK(p.in_mw == 7694 && p.battery_mw == -1597 && p.load_mw == 9291);
    p = lq_power_flow(1, 9000, 3000, 4300, 5000);   /* charging: what does not go into the cells runs the tablet */
    CHECK(p.in_mw == 27000 && p.battery_mw == 21500 && p.load_mw == 5500);
    p = lq_power_flow(0, 4800, 1603, 4000, -1000);  /* unplugged: a stale reading of the port counts for nothing */
    CHECK(p.in_mw == 0 && p.battery_mw == -4000 && p.load_mw == 4000);
    p = lq_power_flow(1, 0, 0, 4000, 500);          /* charging, port not read: no load rather than a negative one */
    CHECK(p.in_mw == 0 && p.load_mw == 0);
    CHECK(lq_power_flow(1, 20000, 6000, 4400, 12000).in_mw == 120000);

    CHECK(lq_mean_mhz(0, 3187ull * 1000000000, 0, 1000000000) == 3187);
    CHECK(lq_mean_mhz(5, 5 + 300ull * 500000000 + 1300ull * 500000000, 7, 1000000007) == 800);
    CHECK(lq_mean_mhz(10, 10, 20, 20) == 0);        /* two looks within one window */
    CHECK(lq_mean_mhz(10, 5, 20, 30) == 0);

    CHECK(lq_restart_target("fastboot") == 1 && lq_restart_target("none") == 0 && lq_restart_target("update") == 2);
    CHECK(lq_restart_target("android") == -1 && lq_restart_target("") == -1 && lq_restart_target(0) == -1);
    CHECK(lq_restart_target("fastboot2") == -1 && lq_restart_target("fast") == -1);
    if (!failed) printf("%d", checks);
    return failed != 0;
}
"""
# Where each class of the profile is, and how its keys look in the source.
SOURCES = {'LiuqinStatus': 'package/LiuqinStatus.cpp', 'ShengBacklight': 'package/AppleARMBacklight.cpp',
           'ShengWifiInterface': None}

with tempfile.TemporaryDirectory() as folder:
    source, binary = Path(folder, 'main.c'), Path(folder, 't')
    source.write_text(MAIN)
    subprocess.run([os.environ.get('CC') or 'cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=address,undefined', '-I',
                    str(ROOT / 'package'), str(source), '-o', str(binary)], check=True)
    done = subprocess.run([str(binary)], capture_output=True, text=True)
    if done.returncode:
        raise SystemExit(done.stdout)
    checks = int(done.stdout)

profile = (ROOT / 'status/profile.json5').read_text()
named = re.findall(r'\{ iokit: "(\w+)", key: "([^"]+)"', profile)
named += [('LiuqinStatus', re.search(rf'\b{k}: "([^"]+)"', profile)[1]) for k in ('request', 'pending')]
for name, key in named:
    text = (ROOT / SOURCES[name]).read_text()
    if not re.search(rf'class {name} : public IOService', text):
        raise SystemExit(f'FAIL: no class {name} in {SOURCES[name]}')
    for part in key.replace('{i}', '%u').split('/'):
        if f'"{part}"' not in text:
            raise SystemExit(f'FAIL: {SOURCES[name]} does not publish {key}')
        checks += 1
# What the app may ask for, and the names the driver knows.
known = re.search(r'names\[\d\] = \{(.+?)\}', (ROOT / 'package/LiuqinStatus.h').read_text())[1]
for name in re.findall(r'\{ id: "(\w+)"|cancel_value: "(\w+)"', profile):
    if f'"{"".join(name)}"' not in known:
        raise SystemExit(f'FAIL: LiuqinStatus does not know the restart to {name}')
    checks += 1
# The GPU's load is a number in a line of a text: the expression must find it in the line the driver's format makes.
name, match = re.search(r'gpu_load: \{ sysctl: "([\w.]+)", match: "(.+?)" \}', profile).groups()
diag = (ROOT / 'package/BootDiagExport.c').read_text()
line = re.search(r'"(\[gpu dcvs\][^"]*)\\n"', diag)[1]
found = re.search(match.replace('\\\\', '\\'), re.sub('%u', lambda _, n=iter(range(11, 99)): str(next(n)), line).replace('%%', '%'))
if name.split('.')[1] not in diag or not found or found[1] != '14':   # the fourth number of the line
    raise SystemExit(f'FAIL: gpu_load does not read the busy figure of {line}')
checks += 1
line = re.search(r'"(pen: state[^"]*)\\n"', diag)[1]
for slot, want in (('pen_state', '11'), ('pen_percent', '12')):
    name, match = re.search(slot + r': \{ sysctl: "([\w.]+)", match: "(.+?)" \}', profile).groups()
    numbers = iter(range(11, 99))
    found = re.search(match, re.sub('%[dx]', lambda _: str(next(numbers)), line))
    if name.split('.')[1] not in diag or not found or found[1] != want or re.search(match, line.replace('%d', '-1')):
        raise SystemExit(f'FAIL: {slot} does not read its figure of {line}')
    checks += 1
# What the pen's buttons do: the same numbers in the driver and in the app.
actions = (ROOT / 'package/LiuqinPenActions.h').read_text()
app = (ROOT / 'status/0011-pen-buttons.patch').read_text()
for kind, form in (('click', 'Click'), ('hold', 'Hold')):
    driver = [n.strip()[len(form):].lower() for n in re.search(rf'enum Pen{form} : uint8_t \{{(.+?)\}}', actions, re.S)[1].split(',')]
    shown = [n.lower() for n in re.findall(rf'@"pen\.{kind}\.(\w+)"', app)]
    if driver != [*shown, 'count'] or f'kErhaiPen{form}Count = {len(shown)}' not in app:
        raise SystemExit(f'FAIL: the app calls the pen buttons {shown}, the driver {driver}')
    checks += 1
want = int(re.search(r'kErhaiPenChoices = (0x\w+)', app)[1], 16)
if f'kPenChoices == {want:#010x}' not in (ROOT / 'package/tests/liuqin_pen_host.cpp').read_text():
    raise SystemExit(f'FAIL: {want:#x} is not the default of the driver')
if (ROOT / 'package/LiuqinStatus.cpp').read_text().count('"pen-buttons"') != 3 or 'kDriverKey = @"pen-buttons"' not in app:
    raise SystemExit('FAIL: the app and LiuqinStatus do not name the pen buttons alike')
checks += 2
if not any('ShengWifiInterface' in p.read_text() for p in (ROOT / 'package').glob('*.cpp')):
    raise SystemExit('FAIL: no class ShengWifiInterface')
print(f'status readings: PASS ({checks} checks)')
