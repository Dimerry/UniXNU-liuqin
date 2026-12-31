#!/bin/sh
# On the tablet, in macOS's Terminal, unplugged: sudo sh compare-sched.sh [seconds per turn] [turns of both]
# The battery's power under the clock rules of 0.4.10 (kern.sched_profile=0) and the new ones (1), in turns, while the owner does the
# same thing throughout: nothing, a video, scrolling. Sets back what was in use when it ends or is stopped. Writes no file.
seconds=${1:-60}
turns=${2:-3}
before=$(sysctl -n kern.sched_profile) || exit 1
[ "$(id -u)" = 0 ] || { echo "run it with sudo"; exit 1; }
trap 'sysctl -w kern.sched_profile="$before" >/dev/null' EXIT
trap 'exit 1' INT TERM HUP

# mW out of the battery and the mV x mA that come in by the cable.
power() {
    sysctl -n kern.unixnu_charger_diag | awk '
        function of(name,  i, at) {for (i = 1; i <= NF; ++i) {at = index($i, "="); if (substr($i, 1, at - 1) == name) return substr($i, at + 1)} return 0}
        /^battery:/ {out = -of("mv") * of("ma") / 1e3}
        /^charger:/ {usb = of("mv") * of("ma") / 1e3}
        END {printf "%d %d\n", out, usb}'
}

all=
turn=0
while [ "$turn" -lt "$turns" ]; do
    # 0 1, then 1 0: what drifts with time meets both alike.
    [ $((turn % 2)) = 0 ] && order="0 1" || order="1 0"
    for profile in $order; do
        sysctl -w kern.sched_profile="$profile" >/dev/null || exit 1
        sleep 10
        seen=
        at=0
        while [ "$at" -lt "$seconds" ]; do
            sleep 5
            at=$((at + 5))
            seen="$seen$(power)
"
        done
        line=$(printf '%s' "$seen" | awk '$2 > 500 {cable = 1} {sum += $1; ++n} END {printf "%d %d", sum / n, cable}')
        [ "${line#* }" = 0 ] || { echo "a charger is connected: unplug it and start again"; exit 1; }
        echo "profile $profile: ${line% *} mW"
        all="$all$profile ${line% *}
"
    done
    turn=$((turn + 1))
done
printf '%s' "$all" | awk '
    {sum[$1] += $2; ++n[$1]; if (!($1 in low) || $2 < low[$1]) low[$1] = $2; if (!($1 in high) || $2 > high[$1]) high[$1] = $2}
    END {
        for (p = 0; p < 2; ++p) printf "%s: %d mW (%d to %d)\n", p ? "new" : "old", sum[p] / n[p], low[p], high[p]
        was = sum[0] / n[0]
        if (was > 0) printf "new against old: %+.1f %%%s\n", (sum[1] / n[1] / was - 1) * 100, low[0] <= high[1] && low[1] <= high[0] ? ", within the spread of the turns: no difference shown" : ""
    }'
sysctl -n kern.unixnu_cpufreq kern.unixnu_gpufreq
