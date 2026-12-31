#!/bin/bash
# Runs on the tablet, as root, beside the program made of encode.c ("hwencode"): moving pictures through the chip's encoder under each
# setting of kern.hwencoder, the most careful one first, one picture before many and small ones before the whole screen. The tablet may stop
# at one of them and restart by itself; run the script again then and it says at which. Each step of the encoder is on the medium before
# the next one begins (kern.unixnu_prev_log of the next start), and each line below is in the list before it is tried.
set -u
[ "$(id -u)" = 0 ] || { echo "sudo bash $0"; exit 1; }
sysctl -n kern.hwencoder >/dev/null 2>&1 || { echo "This system has no kern.hwencoder."; exit 1; }
encode=$(cd "$(dirname "$0")" && pwd)/hwencode; user=${SUDO_USER:-root}
[ -x "$encode" ] || { echo "No $encode."; exit 1; }
list=/var/tmp/hwencoder-test.txt
[ "${1:-}" = again ] && rm -f "$list"
if [ -s "$list" ]; then
    cat "$list"
    case $(tail -1 "$list") in begin*) echo "The tablet stopped at the last one.";; esac
    echo "To start over: sudo bash $0 again"
    exit 0
fi
trap 'sysctl -w kern.hwencoder=0 >/dev/null; rm -f /var/tmp/hwencoder-test.264 /var/tmp/hwencoder-test.265' EXIT
try() {   # SETTING codec width height pictures
    echo "begin $*" | tee -a "$list"; sync; sleep 1
    sudo -u "$user" "$encode" "$2" "$3" "$4" "$5" hw 2>&1 | sed 's/^/    /' | tee -a "$list"
    echo "end $1" >> "$list"; sync
}
# 3 pictures copied but not encoded; 13 slow clock and power held; 5 slow clock; 9 power held; 1 as it is meant to be
for setting in 3 13 5 9 1; do
    sysctl -w kern.hwencoder="$setting" >/dev/null || exit 1
    try $setting avc 1280 720 1
    [ $setting = 3 ] || { try $setting avc 1280 720 60; try $setting hevc 1280 720 60; }
    sleep 4   # the video processor is off again, and the next setting's clock counts
done
try 1 avc 2880 1800 120
try 1 hevc 2880 1800 120
echo "All settings ran." | tee -a "$list"
