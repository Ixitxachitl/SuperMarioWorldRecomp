#!/bin/sh
# Pauses the desktop, so that the game can have the HDMI screen to itself, or
# brings it back: hdmi-screen.sh take|give
# smw-hdmi runs it. The desktop's programs stay open; it is the same as pressing
# Ctrl+Alt+F8 there and coming back. "allow" lets this user do that without a
# password, "forbid" undoes it.
cd "$(dirname "$0")" || exit 1
mkdir -p logs
kept=logs/hdmi-desktop
rule=/etc/polkit-1/rules.d/50-smw-recomp.rules
spare=8
say() { echo "HDMI screen: $*"; }
now() { sed 's/^tty//' /sys/class/tty/tty0/active 2>/dev/null; }
switch() { # NUMBER
    [ "$(now)" != "$1" ] || return 0
    timeout 5 busctl --allow-interactive-authorization=no call org.freedesktop.login1 /org/freedesktop/login1/seat/seat0 \
        org.freedesktop.login1.Seat SwitchTo u "$1" >/dev/null 2>&1 ||
        timeout 5 sudo -n chvt "$1" >/dev/null 2>&1 || return 1
    for _ in 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15 16 17 18 19 20; do
        [ "$(now)" != "$1" ] || return 0
        sleep 0.1
    done
    return 1
}

case "${1:-}" in
take)
    desktop="$(now)"
    [ -n "$desktop" ] || { say "this system has no terminals to switch"; exit 1; }
    [ "$desktop" != "$spare" ] || exit 0 # still there from before
    echo "$desktop" >"$kept"
    switch "$spare" && exit 0
    rm -f "$kept"
    say "not allowed to pause the desktop; to allow it: ./hdmi-screen.sh allow"
    exit 1 ;;
give)
    [ -f "$kept" ] || exit 0
    # Only if nobody went elsewhere meanwhile.
    if [ "$(now)" = "$spare" ]; then
        switch "$(cat "$kept")" || { say "cannot bring the desktop back; press Ctrl+Alt+F$(cat "$kept")"; exit 1; }
    fi
    rm -f "$kept" ;;
allow)
    user="$(id -un)"
    echo "polkit.addRule(function(action, subject) {
    if (action.id == \"org.freedesktop.login1.chvt\" && subject.user == \"$user\") return polkit.Result.YES;
});" | sudo tee "$rule" >/dev/null && echo "$user may now switch between the desktop and the game." ;;
forbid)
    sudo rm -f "$rule" && echo "Undone." ;;
*)
    echo "usage: hdmi-screen.sh take|give|allow|forbid" >&2
    exit 2 ;;
esac
