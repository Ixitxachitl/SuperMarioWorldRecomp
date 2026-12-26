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

# The desktop's taskbar can stay away after the pause, so start it again.
bar=wf-panel-pi
bar_id() { pgrep -o -u "$(id -u)" -x "$bar"; }
remember_bar() {
    rm -f logs/hdmi-taskbar
    id="$(bar_id)" || return 0
    tr '\0' '\n' <"/proc/$id/environ" 2>/dev/null |
        grep -E '^(WAYLAND_DISPLAY|XDG_RUNTIME_DIR)=[A-Za-z0-9/_.-]+$' >logs/hdmi-taskbar
}
restart_bar() {
    [ -s logs/hdmi-taskbar ] || return 0 # none before the pause
    sleep 1.5 # the desktop finds its screens again first
    [ "$(now)" != "$spare" ] || return 0 # paused again already
    old="$(bar_id)"
    [ -z "$old" ] || kill "$old"
    # Raspberry Pi OS starts it again by itself, unless that has ended too.
    for _ in 1 2 3 4 5 6; do
        sleep 0.5
        new="$(bar_id)"
        [ -z "$new" ] || [ "$new" = "$old" ] || { say "taskbar started again"; return 0; }
    done
    [ -z "$new" ] || { say "the taskbar does not end"; return 0; }
    while IFS= read -r setting; do export "$setting"; done <logs/hdmi-taskbar
    setsid "$bar" >/dev/null 2>&1 </dev/null &
    say "taskbar started by the game"
}

case "${1:-}" in
take)
    desktop="$(now)"
    [ -n "$desktop" ] || { say "this system has no terminals to switch"; exit 1; }
    [ "$desktop" != "$spare" ] || exit 0 # still there from before
    echo "$desktop" >"$kept"
    remember_bar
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
    rm -f "$kept"
    # Nobody waits for this.
    setsid sh "$PWD/hdmi-screen.sh" taskbar </dev/null &
    ;;
taskbar)
    restart_bar ;;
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
