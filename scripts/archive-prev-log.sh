#!/bin/sh
# Invoked at launch by org.unixnu.liuqin.bootlog. The clock can still be unset.
set -eu
umask 077
archive=/private/var/db/liuqin-bootlogs
mkdir -p "$archive"
cd "$archive"
boot=$(/usr/sbin/sysctl -n kern.bootsessionuuid)
case "$boot" in ''|*[!0-9A-Fa-f-]*) exit 1 ;; esac
[ ! -f "$boot.bin" ] || exit 0
tmp=$(mktemp .previous.XXXXXX)
trap 'rm -f "$tmp"' EXIT
for attempt in 1 2 3 4 5; do
    if /usr/sbin/sysctl -b kern.unixnu_prev_log > "$tmp" &&
       [ "$(head -c 8 "$tmp")" = SHPREV01 ] && [ "$(wc -c < "$tmp")" -ge 8192 ]; then
        # Publish only complete snapshots. Preserve the acquisition order across RTC resets.
        mv "$tmp" "$boot.bin"
        printf '%s\n' "$boot" >> sessions
        while [ "$(wc -l < sessions)" -gt 4 ]; do
            oldest=$(head -n 1 sessions)
            case "$oldest" in ''|*[!0-9A-Fa-f-]*) exit 1 ;; esac
            rm -f "./$oldest.bin"
            tail -n +2 sessions > "$tmp"
            mv "$tmp" sessions
        done
        exit 0
    fi
    sleep 2
done
exit 1
