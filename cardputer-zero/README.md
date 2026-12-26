# CardputerZero port (work in progress)

Targets the M5Stack CardputerZero: 64-bit ARM Linux on a quad Cortex-A53 at
1 GHz, with a 320x170 panel. The older ESP32 Cardputer cannot run this.

The build variant is `title-cardputer-zero.json`. It leaves out netplay and the
Captain Falcon asset extractor, draws with SDL2 in software, and has its own mod
list in `mods/`: widescreen and co-op, both off.

## Status

- All ROM-independent code compiles for ARM64. The only symbols missing at link
  time are the ones generated from the ROM.
- The game builds from a real ROM and runs on a real device. Without a display
  half the frames take under 14.8 ms, inside the 16.6 ms that 60 fps allows.
- On the panel it reached 45.5 fps, because the game waited for each picture to
  be sent. `patches/present-thread.patch` moves that to a second thread, so the
  panel skips pictures instead. This has only run under QEMU so far.
- Loading pauses of 0.5 to 1.5 seconds happen on a few frames. Not yet explained.
- The engine speed test has run on a real device: per frame, on one core, 6.3 ms
  for a 4:3 picture, 9.0 ms for widescreen and 3.9 ms for sound.
- **Not done:** a full-screen 320x170 view, the key layout, and `.deb` packaging.

## Setup

On 64-bit Ubuntu 24.04, including WSL on Windows:

    cardputer-zero/setup-ubuntu.sh

It adds the ARM64 package server to apt and installs the cross-compiler, Rust and
the ARM64 SDL2 packages.

## Speed test (no ROM)

    cardputer-zero/build.sh bench

`prebuilt/cz-engine-bench` is that program already built. It times the emulated
graphics and sound hardware and the scale to 320x170 on one core, with synthetic
data. It does not time game code, the title's own renderer, SDL or the panel.

## Game build

Needs your own US ROM.

    cardputer-zero/build.sh game /path/to/smw.sfc

This first applies `patches/` to the engine in `snesrecomp/`, then writes
`build/smw-cardputer.tar.gz`. On the device, unpack it and run
`./run-test.sh` for the game's cost without a display, or `./run-test.sh screen`
to show it on the panel.

The archive contains the ROM and code compiled from it. Keep it to yourself: do
not publish it or a package containing it.
