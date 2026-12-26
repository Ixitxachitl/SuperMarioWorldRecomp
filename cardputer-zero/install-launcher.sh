#!/bin/sh
# Adds the game to the CardputerZero launcher. "remove" takes it out again.
# The game, its saves and settings stay in this folder.
set -eu
here="$(cd "$(dirname "$0")" && pwd)"
base=/usr/share/APPLaunch
if [ "${1:-}" = remove ]; then
    sudo rm -f "$base/applications/smw-recomp.desktop" "$base/bin/smw-recomp" "$base/share/images/smw-recomp.png"
    echo "Removed from the launcher. The game is still in $here"
    exit
fi
[ -d "$base/applications" ] || { echo "$base/applications is missing: is this the stock launcher?" >&2; exit 1; }
entry="$(mktemp)"
start="$(mktemp)"
trap 'rm -f "$entry" "$start"' EXIT
# The launcher takes quotes in Exec as part of the file name and then hides the
# entry, so Exec names a script without spaces, which starts the game.
cat >"$start" <<EOF
#!/bin/sh
exec "$here/play.sh"
EOF
cat >"$entry" <<EOF
[Desktop Entry]
Name=SMW
Exec=$base/bin/smw-recomp
Terminal=false
Icon=share/images/smw-recomp.png
Type=Application
Categories=Game;
EOF
sudo install -D -m 0644 "$here/icon.png" "$base/share/images/smw-recomp.png"
sudo install -D -m 0755 "$start" "$base/bin/smw-recomp"
sudo install -m 0644 "$entry" "$base/applications/smw-recomp.desktop"
echo "Added SMW to the launcher."
