#!/bin/sh
# Runs on the CardputerZero. Lets the game run by itself and prints how long
# each frame takes.
#   ./run-test.sh          no picture or sound output: game cost alone
#   ./run-test.sh screen   on the panel, with sound
cd "$(dirname "$0")" || exit 1
frames="${FRAMES:-3000}"
fullscreen=1
if [ "${1:-}" != screen ]; then
    export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy
    # The dummy driver's "screen" is a large monitor. A window keeps the
    # panel's own 320x170.
    fullscreen=0
fi

# The game rewrites config.ini when it runs, so set these every time. Rewind
# is off because it saves a snapshot every few frames.
awk -v full="$fullscreen" '
function rewind() { print "[Rewind]"; print "Enabled = 0" }
/^\[/ {
    section = $0
    if (section == "[Rewind]") { rewind(); seen = 1; next }
    print
    if (section == "[Graphics]") {
        print "WindowSize = 320x170"
        print "Fullscreen = " full
        print "OutputMethod = SDL-Software"
        print "Renderer = software"
        print "VSync = 0"
    }
    next
}
section == "[Graphics]" && /^(WindowSize|Fullscreen|OutputMethod|Renderer|VSync) *=/ { next }
section == "[Rewind]" && /^Enabled *=/ { next }
{ print }
END { if (!seen) { print ""; rewind() } }' config.ini >config.new && mv config.new config.ini

rm -f timing.csv
SNESRECOMP_RUN_FRAMES="$frames" SNESRECOMP_FRAME_TIMING="$PWD/timing.csv" \
    ./SuperMarioWorldCardputerZero --no-launcher --rom smw.sfc >run.log 2>&1
code=$?
if [ ! -s timing.csv ]; then
    echo "The game stopped with code $code and no timings. Last messages:"
    grep -v '^{"snesrecomp' run.log | tail -n 25
    exit 1
fi
grep -E '^Renderer:|^Display:|SDL init ok' run.log
awk -F, '
NR == 1 { for (i = 1; i <= NF; i++) col[$i] = i; next }
{
    n++; t = 0
    parts = split("guest raster acquire compose present", s, " ")
    for (k = 1; k <= parts; k++) { v = $col[s[k] "_ms"]; sum[s[k]] += v; t += v }
    printf "%.3f %d %.1f %.1f\n", t, $1, $col["guest_ms"], $col["guest_periods"] >"work.txt"
    work += t; if (t > 16.64) late++
    wait += $col["wait_ms"]; span = $col["field_seconds"]
}
END {
    if (!n) { print "No frames were recorded."; exit 1 }
    printf "frames %d, %.1f per second\n", n, n / span
    for (k = 1; k <= parts; k++) printf "  %-8s %7.3f ms\n", s[k], sum[s[k]] / n
    printf "work per frame  avg %.3f ms, idle %.3f ms\n", work / n, wait / n
    printf "over the 60 fps limit: %d of %d (%.1f%%)\n", late, n, 100 * late / n
}' timing.csv
sort -n work.txt | awk '
{ t[NR] = $1; f[NR] = $2; g[NR] = $3; c[NR] = $4 }
function at(p,  i) { i = int(NR * p); return t[i < 1 ? 1 : i] }
END {
    printf "half under %.3f ms, 95%% under %.3f ms, 99%% under %.3f ms\n", at(.5), at(.95), at(.99)
    print "slowest frames (console frames = time the same work takes on a real SNES):"
    for (i = NR; i > NR - 5 && i > 0; i--)
        printf "  frame %-5d %7.1f ms, game code %7.1f ms, %.1f console frames\n", f[i], t[i], g[i], c[i]
}'
rm -f work.txt
