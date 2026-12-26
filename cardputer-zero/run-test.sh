#!/bin/sh
# Runs on the CardputerZero. Plays the title screen demo and prints how long
# each frame takes.
#   ./run-test.sh          no picture or sound output: game cost alone
#   ./run-test.sh screen   on the panel, with sound
cd "$(dirname "$0")" || exit 1
frames="${FRAMES:-3000}"
if [ "${1:-}" != screen ]; then
    export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy
fi
rm -f timing.csv
SNESRECOMP_RUN_FRAMES="$frames" SNESRECOMP_FRAME_TIMING="$PWD/timing.csv" \
    ./SuperMarioWorldCardputerZero --no-launcher --rom smw.sfc >run.log 2>&1
code=$?
if [ ! -s timing.csv ]; then
    echo "The game stopped with code $code and no timings. Last messages:"
    tail -n 25 run.log
    exit 1
fi
awk -F, '
NR == 1 { for (i = 1; i <= NF; i++) col[$i] = i; next }
{
    n++; t = 0
    for (k = 1; k <= split("guest raster acquire compose present", s, " "); k++) {
        v = $col[s[k] "_ms"]; sum[s[k]] += v; t += v
    }
    work += t; if (t > 16.64) late++
    if (t > worst) worst = t
    wait += $col["wait_ms"]
}
END {
    if (!n) { print "No frames were recorded."; exit 1 }
    printf "frames %d\n", n
    for (k = 1; k in s; k++) printf "  %-8s %7.3f ms\n", s[k], sum[s[k]] / n
    printf "work per frame  avg %.3f ms, worst %.3f ms, idle %.3f ms\n", work / n, worst, wait / n
    printf "over the 60 fps limit: %d of %d (%.1f%%)\n", late, n, 100 * late / n
}' timing.csv
