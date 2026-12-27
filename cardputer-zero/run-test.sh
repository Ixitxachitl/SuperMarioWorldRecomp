#!/bin/sh
# Runs on the CardputerZero. Lets the game run by itself and prints how long
# each frame takes.
#   ./run-test.sh               no picture or sound output: game cost alone
#   ./run-test.sh screen        on the panel, with sound
#   ./run-test.sh screen wide   the same in real widescreen
#   ./run-test.sh play          play it yourself; hold Esc to end and see the times,
#                               and what code the slow frames ran
#   ./run-test.sh record        the same, and list the code that was not converted,
#                               to build a hack again with it
#   ./run-test.sh profile       like the first, and list what a hack's time goes to
cd "$(dirname "$0")" || exit 1
. ./settings.sh
frames="${FRAMES:-3000}"
rm -f profile.txt
case "${1:-}" in profile | play | record) export SMW_PROFILE="$PWD/profile.txt" ;; esac
cp config.ini config.kept
view=filled
case " $* " in *" wide "*) view=wide ;; esac
if [ "${1:-}" = record ]; then
    rm -f recorded.json recorded.jsonl
    export SNESRECOMP_TIER2_CAPTURE=1 SNESRECOMP_TIER2_MANIFEST="$PWD/recorded.json"
fi
if [ "${1:-}" = play ] || [ "${1:-}" = record ]; then
    use_panel
    configure 1
    frames=0
elif [ "${1:-}" = screen ]; then
    use_panel
    configure 1 "$view"
else
    export SDL_VIDEODRIVER=dummy SDL_AUDIODRIVER=dummy
    # The dummy driver's "screen" is a large monitor. A window keeps the
    # panel's own 320x170.
    configure 0 "$view"
fi
mods_off
[ "${SDL_AUDIODRIVER:-}" = dummy ] || sh ./hdmi-sound.sh prepare
usual="$(sh ./hdmi-sound.sh usual 2>/dev/null)"
[ -z "$usual" ] || export PULSE_SINK="$usual"

rm -f timing.csv
# What else is running, and how fast the processor may go while it does.
cpu=/sys/devices/system/cpu/cpu0/cpufreq
busy() { awk '/^cpu / { print $2 + $3 + $4 + $7 + $8, $5 + $6 }' /proc/stat; }
before="$(busy)"; sleep 1; after="$(busy)"
echo "$before $after" | awk '{ b = $3 - $1; i = $4 - $2; if (b + i) printf "Before the game: %.0f%% of the processor in use\n", 100 * b / (b + i) }'
[ -r "$cpu/scaling_governor" ] &&
    echo "Processor speed: $(cat "$cpu/scaling_governor"), up to $(($(cat "$cpu/scaling_max_freq") / 1000)) MHz"
speeds() { cat "$cpu/stats/time_in_state" 2>/dev/null; }
speeds >speeds.txt
before="$(busy)"
memory() { awk '/^(MemAvailable|SwapFree|CmaFree):/ { printf " %s %d MB", $1, $2 / 1024 }' /proc/meminfo; }
swapped() { awk '/^pswp/ { n += $2 } END { print n + 0 }' /proc/vmstat; }
memory_before="$(memory)"
swapped_before="$(swapped)"
[ "$frames" = 0 ] || export SNESRECOMP_RUN_FRAMES="$frames"
SNESRECOMP_FRAME_TIMING="$PWD/timing.csv" \
    ./SuperMarioWorldCardputerZero --no-launcher --rom smw.sfc >run.log 2>&1
code=$?
after="$(busy)"
echo "$before $after" | awk '{ b = $3 - $1; i = $4 - $2; if (b + i) printf "During the game: %.0f%% of the processor in use\n", 100 * b / (b + i) }'
speeds | awk 'NR == FNR { was[$1] = $2; next } { used[$1] = $2 - was[$1]; all += used[$1] }
END { if (!all) exit; printf "Time at each speed:"; for (f in used) if (used[f]) printf " %d MHz %.0f%%", f / 1000, 100 * used[f] / all; print "" }' speeds.txt -
rm -f speeds.txt
sh ./hdmi-screen.sh give >>run.log 2>&1
sh ./hdmi-sound.sh off >>run.log 2>&1
echo "Memory before:$memory_before, after:$(memory), pages swapped: $(($(swapped) - swapped_before))"
throttled="$(vcgencmd get_throttled 2>/dev/null)" && echo "Slowed by heat or power: $throttled (0x0 means never)"
# A test does not change the view the player chose.
if [ "$frames" = 0 ]; then rm -f config.kept; else mv config.kept config.ini; fi
if [ ! -s timing.csv ]; then
    echo "The game stopped with code $code and no timings. Last messages:"
    grep -v '^{"snesrecomp' run.log | tail -n 25
    exit 1
fi
screen_errors="$(grep -ciE 'eglSwapBuffers failed|could not (queue pageflip|set videomode|lock front)' run.log)"
[ "$screen_errors" = 0 ] || echo "The screen refused $screen_errors pictures"
grep -E '^Renderer:|^Panel:|^Display:|^HDMI|^Slowdown|SDL init ok' run.log
sed -n 's/^Sound:.*"underrun_events":\([0-9]*\).*"stretch_frames":\([0-9]*\).*"recoveries":\([0-9]*\).*/Sound: ran dry \1 times, \2 samples stretched, \3 restarts/p' run.log
sed -n 's/.*"processor":"S-CPU".*"native_percent":\([0-9.]*\),"interpreted_percent":\([0-9.]*\),"idle_percent":\([0-9.]*\).*/Game code: \1% converted, \2% interpreted, \3% waiting/p' run.log
awk -F, '
NR == 1 { for (i = 1; i <= NF; i++) col[$i] = i; next }
{
    n++; t = 0
    parts = split("guest raster acquire compose present", s, " ")
    for (k = 1; k <= parts; k++) { v = $col[s[k] "_ms"]; sum[s[k]] += v; t += v }
    printf "%.3f %d %.1f %.1f\n", t, $1, $col["guest_ms"], $col["guest_periods"] >"work.txt"
    work += t; if (t > 16.64) late++
    periods += $col["guest_periods"]
    wait += $col["wait_ms"]; span = $col["field_seconds"]
}
END {
    if (!n) { print "No frames were recorded."; exit 1 }
    printf "frames %d, %.1f per second, %.1f%% of full speed\n", n, n / span, 100 * periods / span / 60.0988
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
if [ -s profile.txt ]; then
    # A line every 2 ms of the game thread's work: "place caller frame address".
    # A slow frame has more of them than fit in its time.
    awk 'NR == FNR { lines[$3]++; next } lines[$3] >= 9' profile.txt profile.txt >slow.txt
    awk '{ if (!seen[$3]++) frames++; if ($4 != "000000") old++ }
    END { if (NR) printf "Slow frames by the processor'"'"'s own time: %d, of that %.0f%% in code that is not converted\n", frames, 100 * old / NR }' slow.txt
    awk '$4 != "000000" { place[substr($4, 1, 5)]++ }
    END { for (p in place) printf "  %5.1f%% game code at $%s0\n", 100 * place[p] / NR, p }' slow.txt | sort -rn | head -n 16
    names() { # FILE LINES
        { gzip -dc functions.gz; awk '{ s = $1; while (length(s) < 16) s = "0" s; print s, "?" }' "$1"; } |
            LC_ALL=C sort -s -k1,1 | awk '
$2 != "?" { name = $2; next }
length($1) == 16 && $1 >= "0000000010000000" { name = "(outside the game: system libraries)" }
{ n++; hits[name]++; if (name ~ /_[0-9A-F]{6}_M[01]X[01]/) converted++ }
END {
    if (n) printf "  %5.1f%% converted code itself\n", 100 * converted / n
    for (name in hits) printf "  %5.1f%% %s\n", 100 * hits[name] / n, name
}' | sort -rn | head -n "$2"
    }
    echo "Where the time of slow frames went:"
    names slow.txt 16
    if [ "${1:-}" = profile ]; then
        echo "Where the game thread's time went:"
        names profile.txt "${LINES_SHOWN:-45}"
    fi
    rm -f slow.txt
fi
