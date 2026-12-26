#!/bin/sh
# Adds the game to the CardputerZero launcher. "remove" takes it out again.
# The game, its saves and settings stay in this folder.
set -eu
here="$(cd "$(dirname "$0")" && pwd)"
base=/usr/share/APPLaunch
if [ "${1:-}" = remove ]; then
    sudo rm -f "$base/applications/smw-recomp.desktop" "$base/share/images/smw-recomp.png"
    echo "Removed from the launcher. The game is still in $here"
    exit
fi
[ -d "$base/applications" ] || { echo "$base/applications is missing: is this the stock launcher?" >&2; exit 1; }
entry="$(mktemp)"
trap 'rm -f "$entry"' EXIT
cat >"$entry" <<EOF
[Desktop Entry]
Name=SMW
Exec="$here/play.sh"
Terminal=false
Icon=share/images/smw-recomp.png
Type=Application
Categories=Game;
EOF
sudo install -D -m 0644 "$here/icon.png" "$base/share/images/smw-recomp.png"
sudo install -m 0644 "$entry" "$base/applications/smw-recomp.desktop"
echo "Added SMW to the launcher."
