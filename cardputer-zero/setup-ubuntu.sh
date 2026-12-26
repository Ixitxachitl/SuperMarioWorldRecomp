#!/usr/bin/env bash
# Prepare 64-bit Ubuntu 24.04 (a PC, or WSL on Windows) to build the game.
# Installs the cross-compiler, Rust and the ARM64 SDL2 packages, and fetches
# the engine submodules. Safe to run again.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
. /etc/os-release
if [ "$ID $VERSION_ID $(dpkg --print-architecture)" != "ubuntu 24.04 amd64" ]; then
    echo "This script is for 64-bit Ubuntu 24.04, not $PRETTY_NAME." >&2
    exit 1
fi
sudo=sudo; [ "$(id -u)" = 0 ] && sudo=

# ARM64 packages live on another server. Limit the stock sources to amd64 so
# that apt does not look for ARM64 packages there.
$sudo dpkg --add-architecture arm64
printf 'APT::Architectures { "amd64"; "arm64"; };\n' |
    $sudo tee /etc/apt/apt.conf.d/90cardputer-zero >/dev/null
stock=/etc/apt/sources.list.d/ubuntu.sources
if [ -f "$stock" ] && ! grep -q '^Architectures:' "$stock"; then
    $sudo cp "$stock" "$stock.before-cardputer-zero"
    $sudo sed -i '/^Types:/a Architectures: amd64' "$stock"
fi
$sudo tee /etc/apt/sources.list.d/cardputer-zero-arm64.sources >/dev/null <<'S'
Types: deb
URIs: http://ports.ubuntu.com/ubuntu-ports/
Suites: noble noble-updates noble-security
Components: main universe
Architectures: arm64
Signed-By: /usr/share/keyrings/ubuntu-archive-keyring.gpg
S
$sudo apt-get update
$sudo apt-get install -y --no-install-recommends \
    build-essential ca-certificates cmake git ninja-build pkg-config \
    python3 python3-venv rustup \
    gcc-aarch64-linux-gnu g++-aarch64-linux-gnu \
    libsdl2-dev:arm64 libgles2-mesa-dev:arm64 libgl-dev:arm64 \
    libopengl-dev:arm64 zlib1g-dev:arm64

git -C "$root" submodule update --init --recursive --depth 1 snesrecomp recomp-ui
# The analyzer pins its Rust version; install that one.
rust="$(sed -n 's/^channel = "\(.*\)"/\1/p' "$root/snesrecomp/recompiler-rs/rust-toolchain.toml")"
rustup toolchain install "$rust" --no-self-update --profile minimal --component clippy --component rustfmt
echo
echo "Ready. Next: cardputer-zero/build.sh game /path/to/smw.sfc"
