#!/usr/bin/env python3
"""Stage the board's own programs and their launchd jobs for the Data addon (board.toml wifi_tool).

The Wi-Fi supplicant: wpa_supplicant 2.12 with Ath12kWifi's driver for the control socket of the
Wi-Fi stack in the kernel (build-liuqin-ath11k.py). It does the password handshakes, WPA3's among them; networks and passwords come from
macOS over that socket, and none are written to a file.

The jobs are plists of /Library/LaunchDaemons and /Library/LaunchAgents (daemons_prefix in the report is their parent), which launchd
loads itself; the programs run from /private/var/ngpu/bin. The radio's firmware is the tablet's own, read from its modem partition, so nothing of it is staged here.
From UniXNU-sheng's script of the same name.

The Metal driver for gpu-turnip=1, when LIUQIN_TURNIP_METAL names the TurnipMetal.bundle of build-turnip-metal.py. It goes beside the m2v
plug-in in /Library/GPUBundles, and the kernel names the one that is to be loaded.

The on-screen keyboards, the job and the application in /Library/Input Methods: liuqin_osk.py. A job that turns off the one of the system's
that cannot work here.

MiPadTools, the menu bar's status app, when LIUQIN_STATUS_APP names the application of build-status-app.sh: in /Applications with its device
profile, and a job that opens it at login. The kernel writes it with the rest at each start, so a deleted one is back after the next."""
import argparse
import hashlib
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys

import liuqin_osk
from liuqin_wifi_sources import prepare_shared, run_shared

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('output', type=Path)
parser.add_argument('target', choices=('macos27',))
parser.add_argument('--page-size', choices=('4096', '16384'), default=os.environ.get('UNIXNU_PAGE_SIZE', '16384'))
args = parser.parse_args()
out = args.output.resolve()
out.mkdir(parents=True, exist_ok=True)
(out / 'report.json').unlink(missing_ok=True)

shared = prepare_shared()
run_shared(shared, sys.executable, 'tools/build-supplicant.py', '--target', 'macos')

for name in ('bin', 'etc/wifi', 'daemons', 'daemons/LaunchDaemons', 'daemons/LaunchAgents', 'Applications'):
    shutil.rmtree(out / name, ignore_errors=True)
    (out / name).mkdir(parents=True)
binary = out / 'bin/unixnu-wpa_supplicant'
shutil.copy2(shared / 'out/wpa-macos/bin/wpa_supplicant', binary)
binary.chmod(0o755)
entitlements = out / 'entitlements.plist'
entitlements.write_bytes(plistlib.dumps({}))
subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', args.page_size, '--identifier', 'org.unixnu.wifi.supplicant',
                '--entitlements', entitlements, binary], check=True)
subprocess.run(['codesign', '--verify', '--strict', binary], check=True)
detail = subprocess.run(['codesign', '--display', '--verbose=4', binary], check=True, capture_output=True, text=True).stderr
cdhash = re.search(r'^CDHash=([0-9a-f]{40})$', detail, re.M)
if not cdhash:
    raise SystemExit('signed supplicant has no CDHash')
(out / 'etc/wifi/wpa_supplicant.conf').write_text('# Networks come from macOS over the control socket.\nap_scan=1\n')
# -s: warnings and errors go to syslog; no log file grows on Data.
job = {'Label': 'org.unixnu.wifi.supplicant',
       'ProgramArguments': ['/private/var/ngpu/bin/unixnu-wpa_supplicant', '-Dsheng', '-ien0',
                            '-c/private/var/ngpu/etc/wifi/wpa_supplicant.conf', '-q', '-s'],
       'RunAtLoad': True, 'KeepAlive': True, 'ThrottleInterval': 3, 'UserName': 'root', 'Umask': 0o77, 'ProcessType': 'Interactive'}
(out / 'daemons/LaunchDaemons/org.unixnu.wifi.supplicant.plist').write_bytes(plistlib.dumps(job))
# Save the opaque previous-boot window before a second reboot replaces it.
archive = {'Label': 'org.unixnu.liuqin.bootlog', 'RunAtLoad': True, 'ProcessType': 'Background',
           'ProgramArguments': ['/bin/sh', '-c', Path(__file__).with_name('archive-prev-log.sh').read_text()]}
(out / 'daemons/LaunchDaemons/org.unixnu.liuqin.bootlog.plist').write_bytes(plistlib.dumps(archive))
# com.apple.prngseedd has the Secure Enclave mix new entropy into the generator. Here is none, its program ends at once, and launchd starts
# it again and again (58 times in the first 25 minutes of start 18). yzddmr6/onepluspad-2pro-macos disables it too (image/disabled-jobs). launchd keeps that
# on Data and reads it when it loads the job: from the second start on.
quiet = {'Label': 'org.unixnu.disabled-jobs', 'ProgramArguments': ['/bin/launchctl', 'disable', 'system/com.apple.prngseedd'],
         'RunAtLoad': True, 'UserName': 'root'}
(out / 'daemons/LaunchDaemons/org.unixnu.disabled-jobs.plist').write_bytes(plistlib.dumps(quiet))
# Settings for everybody on the tablet. Written once: one that the owner has changed stays, and a user's own goes before it.
def setting(label, domain, key, value):
    place = f'/Library/Preferences/{domain} {key}'
    job = {'Label': label, 'ProgramArguments': [
               '/bin/sh', '-c', f'/usr/bin/defaults read {place} >/dev/null 2>&1 || /usr/bin/defaults write {place} -bool {value}'],
           'RunAtLoad': True, 'UserName': 'root'}
    (out / f'daemons/LaunchDaemons/{label}.plist').write_bytes(plistlib.dumps(job))


# With pairing codes on, macOS 27 lists a device of the same Apple Account in AirDrop only through Apple's registration of devices. Off:
# from yzddmr6/onepluspad-2pro-macos (image/project-links.sh).
setting('org.unixnu.airdrop-codes', 'com.apple.Sharing', 'PINPairingAirDrop', 'false')
# A restart ends the Finder without its quitting, so AppKit keeps the state of its windows and opens them again at the next login, whatever
# loginwindow is told about reopening applications. The owner wants the desktop alone.
setting('org.unixnu.finder-windows', 'com.apple.finder', 'ApplePersistenceIgnoreState', 'true')
# loginwindow looks up root's per-user cache directory before automatic login changes its euid to the user. Its Metal compiler then tries to
# create .../C/com.apple.loginwindow/com.apple.metal, which fails because root's cache directory is 0700. The Data seed makes that directory
# searchable and pre-creates the user's cache directories; this job keeps their owner in step with the auto-login or console user (every user,
# not one name), also when loginwindow's root phase created a directory first.
loginwindow_cache = r"""ROOT=/private/var/folders/zz/zyxvpxvq6csfxvn_n0000000000000/C
PREFS=/Library/Preferences/com.apple.loginwindow.plist
fix() {
  user=$(/usr/bin/stat -f '%Su' /dev/console 2>/dev/null || true)
  case "$user" in ''|root) user=$(/usr/bin/plutil -extract autoLoginUser raw -o - "$PREFS" 2>/dev/null || true);; esac
  case "$user" in ''|root) return 0;; esac
  /usr/bin/id "$user" >/dev/null 2>&1 || return 0
  uid=$(/usr/bin/id -u "$user") || return 0
  gid=$(/usr/bin/id -g "$user") || return 0
  /bin/mkdir -p "$ROOT/com.apple.loginwindow/com.apple.metal" "$ROOT/com.apple.loginwindow/com.apple.metalfe" 2>/dev/null || return 0
  /usr/sbin/chown -R "$uid:$gid" "$ROOT/com.apple.loginwindow" 2>/dev/null || return 0
  /bin/chmod 755 "$ROOT/com.apple.loginwindow" "$ROOT/com.apple.loginwindow/com.apple.metal" "$ROOT/com.apple.loginwindow/com.apple.metalfe" 2>/dev/null || true
}
i=0
while [ "$i" -lt 10 ]; do fix; /bin/sleep 1; i=$((i + 1)); done
"""
cache_job = {'Label': 'org.unixnu.loginwindow-cache', 'RunAtLoad': True, 'UserName': 'root', 'ProcessType': 'Background',
             'ProgramArguments': ['/bin/sh', '-c', loginwindow_cache]}
(out / 'daemons/LaunchDaemons/org.unixnu.loginwindow-cache.plist').write_bytes(plistlib.dumps(cache_job))
liuqin_osk.stage(out, out / 'bin', out / 'daemons', args.page_size)
camera = Path(__file__).resolve().parents[1] / 'userland/camera'
if (camera / 'build.sh').is_file():
    subprocess.run(['bash', str(camera / 'build.sh'), str(out)], check=True)
# IconServices keeps a root-owned app icon cache in /Library/Caches; refresh it once per
# LiuqinCamera bundle change so Applications and Launchpad pick up the painted icon and name.
icon_script = (
    'app=/Applications/LiuqinCamera.app; '
    '[ -d "$app" ] || exit 0; '
    'stamp=/Users/Shared/LiuqinCamera/.icon-stamp; '
    'hash=$(/usr/bin/shasum -a 256 "$app/Contents/Info.plist" "$app/Contents/Resources/Assets.car" '
    '"$app/Contents/Resources/AppIcon.icns" "$app/Contents/MacOS/LiuqinCamera" 2>/dev/null '
    '| /usr/bin/shasum -a 256 | /usr/bin/cut -d" " -f1); '
    '[ -n "$hash" ] || exit 0; '
    '[ -f "$stamp" ] && [ "$(cat "$stamp" 2>/dev/null)" = "$hash" ] && exit 0; '
    'rm -rf /Library/Caches/com.apple.iconservices.store; '
    'mkdir -p /Users/Shared/LiuqinCamera; '
    '/usr/bin/touch "$app" "$app/Contents/Info.plist"; '
    '/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister -f "$app" >/dev/null 2>&1; '
    'printf "%s\n" "$hash" > "$stamp"; '
    '/usr/bin/killall iconservicesd >/dev/null 2>&1; '
    '/usr/bin/killall iconservicesagent >/dev/null 2>&1; '
    '/usr/bin/killall Dock >/dev/null 2>&1; true'
)
icon_job = {'Label': 'org.unixnu.camera-icon-refresh',
            'ProgramArguments': ['/bin/sh', '-c', icon_script],
            'RunAtLoad': True, 'UserName': 'root'}
(out / 'daemons/LaunchDaemons/org.unixnu.camera-icon-refresh.plist').write_bytes(plistlib.dumps(icon_job))
# Apply the camera tuning preset saved by Liuqin Camera at boot so every camera client
# (Virtual UVC, Photo Booth, FaceTime) gets the same defaults before the app is opened.
camera_tuning_script = r"""
f=/Users/Shared/LiuqinCamera/tuning.conf
[ -r "$f" ] || exit 0
exp=-500; con=1160; sat=1500; blk=0; wht=255000
wba=1; wbb=0; wbg=0; fliph=0; rearflip=2
while IFS='=' read -r k v; do
  [ -n "$k" ] || continue
  case "$k" in
    exposureEV|exposure) exp=$(/usr/bin/awk -v x="$v" 'BEGIN{printf "%.0f", x*1000}') ;;
    contrast) con=$(/usr/bin/awk -v x="$v" 'BEGIN{printf "%.0f", x*1000}') ;;
    saturation) sat=$(/usr/bin/awk -v x="$v" 'BEGIN{printf "%.0f", x*1000}') ;;
    black|blackLevel) blk=$(/usr/bin/awk -v x="$v" 'BEGIN{printf "%.0f", x*1000}') ;;
    white|whiteLevel) wht=$(/usr/bin/awk -v x="$v" 'BEGIN{printf "%.0f", x*1000}') ;;
    wbAuto) wba=$(/usr/bin/awk -v x="$v" 'BEGIN{printf "%.0f", x >= 0.5 ? 1 : 0}') ;;
    wbBalance) wbb=$(/usr/bin/awk -v x="$v" 'BEGIN{printf "%.0f", x*1000}') ;;
    wbGreenRed) wbg=$(/usr/bin/awk -v x="$v" 'BEGIN{printf "%.0f", x*1000}') ;;
    flipH|mirror) fliph=$(/usr/bin/awk -v x="$v" 'BEGIN{printf "%.0f", x >= 0.5 ? 1 : 0}') ;;
    rearFlip) rearflip=$(/usr/bin/awk -v x="$v" 'BEGIN{printf "%.0f", x >= 0.5 ? 2 : 0}') ;;
  esac
done < "$f"
/usr/sbin/sysctl -w kern.liuqin_cam_exposure_ev="$exp" kern.liuqin_cam_contrast="$con" \
  kern.liuqin_cam_saturation="$sat" kern.liuqin_cam_black="$blk" kern.liuqin_cam_white="$wht" \
  kern.liuqin_cam_wb_auto="$wba" kern.liuqin_cam_wb_balance="$wbb" \
  kern.liuqin_cam_wb_green_red="$wbg" kern.liuqin_cam_flip_h="$fliph" \
  kern.liuqin_rear_cam_flip="$rearflip" >/dev/null 2>&1 || true
"""
camera_tuning_job = {'Label': 'org.unixnu.camera-tuning',
                     'ProgramArguments': ['/bin/sh', '-c', camera_tuning_script],
                     'RunAtLoad': True, 'UserName': 'root', 'ProcessType': 'Background'}
(out / 'daemons/LaunchDaemons/org.unixnu.camera-tuning.plist').write_bytes(plistlib.dumps(camera_tuning_job))
rotate_dir = Path(__file__).resolve().parents[1] / 'userland/rotate'
if (rotate_dir / 'liuqin-rotated.m').is_file():
    rot_bin = out / 'bin/liuqin-rotated'
    subprocess.run(['xcrun', '--sdk', 'macosx', 'clang', '-target', 'arm64e-apple-macos27.0',
                    '-Wall', '-Wextra', '-Werror', '-O2', '-fobjc-arc', '-fblocks', '-Wl,-fatal_warnings',
                    rotate_dir / 'liuqin-rotated.m',
                    '-framework', 'Foundation', '-framework', 'CoreGraphics', '-o', rot_bin], check=True)
    rot_bin.chmod(0o755)
    subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', args.page_size,
                    '--identifier', 'org.liuqin.rotated', '--entitlements', entitlements, rot_bin], check=True)
    subprocess.run(['codesign', '--verify', '--strict', rot_bin], check=True)
    shutil.copyfile(rotate_dir / 'org.liuqin.rotated.plist', out / 'daemons/LaunchAgents/org.liuqin.rotated.plist')
penhud_dir = Path(__file__).resolve().parents[1] / 'userland/penhud'
if (penhud_dir / 'liuqin-pen-hud.m').is_file():
    penhud_bin = out / 'bin/liuqin-pen-hud'
    subprocess.run(['xcrun', '--sdk', 'macosx', 'clang', '-target', 'arm64e-apple-macos27.0',
                    '-Wall', '-Wextra', '-Werror', '-O2', '-fobjc-arc', '-fblocks', '-Wl,-fatal_warnings',
                    penhud_dir / 'liuqin-pen-hud.m',
                    '-framework', 'Foundation', '-framework', 'AppKit', '-framework', 'QuartzCore', '-o', penhud_bin], check=True)
    penhud_bin.chmod(0o755)
    subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', args.page_size,
                    '--identifier', 'org.liuqin.penhud', '--entitlements', entitlements, penhud_bin], check=True)
    subprocess.run(['codesign', '--verify', '--strict', penhud_bin], check=True)
    shutil.copyfile(penhud_dir / 'org.liuqin.penhud.plist', out / 'daemons/LaunchAgents/org.liuqin.penhud.plist')
status = os.environ.get('LIUQIN_STATUS_APP')
if status:
    folder = Path(__file__).resolve().parents[1] / 'status'
    app = out / 'Applications' / Path(status).name
    shutil.copytree(status, app)
    subprocess.run(['codesign', '--force', '--sign', '-', '--pagesize', args.page_size, app], check=True)
    subprocess.run(['codesign', '--verify', '--strict', app], check=True)
    info = plistlib.loads((app / 'Contents/Info.plist').read_bytes())
    agent = folder / f'{info["CFBundleIdentifier"]}.plist'
    if plistlib.loads(agent.read_bytes())['ProgramArguments'] != [f'/Applications/{app.name}/Contents/MacOS/{info["CFBundleExecutable"]}']:
        raise SystemExit(f'{agent}: does not open {app.name}')
    shutil.copyfile(agent, out / 'daemons/LaunchAgents' / agent.name)
    profile = out / 'daemons/Application Support' / info['CFBundleName'] / 'profile.json5'
    profile.parent.mkdir(parents=True)
    shutil.copyfile(folder / 'profile.json5', profile)
    version = os.environ.get('LIUQIN_VERSION')
    if version:      # the app asks for newer ones; an image without a version is somebody's own build and is not offered any
        named = re.search(r'directory: "/Library/(Application Support/[\w-]+)"', profile.read_text())[1]
        (out / 'daemons' / named).mkdir()
        (out / 'daemons' / named / 'VERSION').write_text(version + '\n')
turnip = os.environ.get('LIUQIN_TURNIP_METAL')
shutil.rmtree(out / 'firmware', ignore_errors=True)
if turnip:
    # The core's one directory of the report whose place in the addon the board chooses; this board has no firmware to put there.
    shutil.copytree(turnip, out / 'firmware')
    subprocess.run(['codesign', '--verify', '--strict', out / 'firmware'], check=True)
files = [path for name in ('bin', 'etc/wifi', 'daemons', 'Applications', *(['firmware'] if turnip else [])) for path in sorted((out / name).rglob('*')) if path.is_file()]
(out / 'report.json').write_text(json.dumps({
    'built': True, 'target': args.target, 'cdhash': cdhash[1], 'daemons_prefix': 'Library',
    **({'firmware_prefix': 'GPUBundles/TurnipMetal.bundle'} if turnip else {}),
    'files': {str(path.relative_to(out)): hashlib.sha256(path.read_bytes()).hexdigest() for path in files},
    'supplicant': json.loads((shared / 'out/wpa-macos/report.json').read_text()),
}, indent=2) + '\n')
print(f'staged signed Wi-Fi supplicant: {out}; CDHash {cdhash[1]}')
