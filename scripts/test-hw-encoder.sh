#!/bin/bash
# Runs on the tablet, as root: encodes one short clip under each setting of kern.hwencoder, the most careful one first. The tablet may
# stop at one of them and restart by itself; run the script again then and it says at which. Each step of the encoder is on the medium
# before the next one begins (kern.unixnu_prev_log of the next start), and each setting is in the list below before it is tried.
set -u
[ "$(id -u)" = 0 ] || { echo "sudo bash $0"; exit 1; }
sysctl -n kern.hwencoder >/dev/null 2>&1 || { echo "This system has no kern.hwencoder."; exit 1; }
list=/var/tmp/hwencoder-test.txt
[ "${1:-}" = again ] && rm -f "$list"
if [ -s "$list" ]; then
    cat "$list"
    case $(tail -1 "$list") in begin*) echo "The tablet stopped at the last one."; esac
    echo "To start over: sudo bash $0 again"
    exit 0
fi
clip=$(find /System/Library/PrivateFrameworks /System/Library/Compositions -name '*.mov' -size +200k 2>/dev/null | head -1)
[ -n "$clip" ] || { echo "No clip found."; exit 1; }
trap 'sysctl -w kern.hwencoder=0 >/dev/null' EXIT
# 3 pictures copied but not encoded; 13 slow clock and power held; 5 slow clock; 9 power held; 1 as it is meant to be
for setting in 3 13 5 9 1; do
    echo "begin $setting" >> "$list"; sync; sleep 1
    sysctl -w kern.hwencoder="$setting" >/dev/null || exit 1
    rm -f /var/tmp/hwencoder-test.mov
    began=$(date +%s)
    avconvert --source "$clip" --preset Preset1280x720 --output /var/tmp/hwencoder-test.mov --duration 2 --replace >/dev/null 2>&1
    result=$?
    sleep 4   # the video processor is off again, and the next setting's clock counts
    echo "end $setting result $result, $(($(date +%s) - began)) s, $(stat -f %z /var/tmp/hwencoder-test.mov 2>/dev/null || echo 0) bytes" >> "$list"; sync
    tail -1 "$list"
done
rm -f /var/tmp/hwencoder-test.mov
echo "All settings ran."
