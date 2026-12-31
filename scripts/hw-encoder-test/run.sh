#!/bin/bash
# Runs on the tablet, as root, beside the program made of encode.c ("hwencode"): moving pictures through the chip's encoder under each
# setting of kern.hwencoder until one works, one picture before many and small ones before the whole screen. What the video processor did is
# in /var/tmp/hwencode-diag-*.txt. The tablet may stop
# at one of them and restart by itself; run the script again then and it says at which. Each step of the encoder is on the medium before
# the next one begins (kern.unixnu_prev_log of the next start), and each line below is in the list before it is tried.
set -u
[ "$(id -u)" = 0 ] || { echo "sudo bash $0"; exit 1; }
sysctl -n kern.hwencoder >/dev/null 2>&1 || { echo "This system has no kern.hwencoder."; exit 1; }
encode=$(cd "$(dirname "$0")" && pwd)/hwencode; user=${SUDO_USER:-root}
[ -x "$encode" ] || { echo "No $encode."; exit 1; }
list=/var/tmp/hwencode-list.txt
sysctl -n kern.hwvideo_diag 2>/dev/null | grep -q "^secure memory" || { echo "This system is older than 0.5.5."; exit 1; }
[ "${1:-}" = again ] && rm -f "$list"
if [ -s "$list" ]; then
    cat "$list"
    case $(tail -1 "$list") in begin*) echo "The tablet stopped at the last one.";; esac
    echo "To start over: sudo bash $0 again"
    exit 0
fi
before=$(sysctl -n kern.hwencoder); trap 'sysctl -w kern.hwencoder="$before" >/dev/null' EXIT
diag=/var/tmp/hwencode-diag; rm -f "$diag"-*.txt
try() {   # SETTING codec width height pictures: true when every picture came back
    echo "begin $*" | tee -a "$list"; sync; sleep 1
    local file="$diag-$1-$2-$3-$5.txt"
    { sleep 3; sysctl -n kern.hwvideo_diag; } > "$file" 2>&1 &   # what the processor does meanwhile, or what it has done
    local look=$!
    sudo -u "$user" "$encode" "$2" "$3" "$4" "$5" hw 2>&1 | sed 's/^/    /' | tee -a "$list"
    local result=${PIPESTATUS[0]}
    wait $look
    echo "end $1" >> "$list"
    if [ "$result" != 0 ]; then
        sleep 12   # a processor that hangs on a picture is reset six seconds after its last session, and its state kept
        { echo "######## afterwards"; sysctl -n kern.hwvideo_diag; } >> "$file" 2>&1
    fi
    chmod 644 "$file"; sync
    return "$result"
}
# 17 as it is meant to be; then with one of the two stages, one of the four pipes too, the power held, and the slow clock as well.
# Each with the firmware's messages. The first setting under which a picture comes back has the longer runs.
for setting in 17 49 113 25 29; do
    sysctl -w kern.hwencoder="$setting" >/dev/null || exit 1
    try $setting avc 1280 720 1 || continue
    echo "A picture came back under $setting." | tee -a "$list"
    sysctl -w kern.hwencoder=$((setting - 16)) >/dev/null   # without the messages, which take time
    try $((setting - 16)) avc 1280 720 60
    try $((setting - 16)) hevc 1280 720 60
    try $((setting - 16)) avc 2880 1800 120
    try $((setting - 16)) hevc 2880 1800 120
    break
done
echo "All settings ran." | tee -a "$list"
