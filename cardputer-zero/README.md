# CardputerZero port (work in progress)

Targets the M5Stack CardputerZero: 64-bit ARM Linux on a quad Cortex-A53 at
1 GHz, with a 320x170 panel. The older ESP32 Cardputer cannot run this.

The build variant is `title-cardputer-zero.json`. It leaves out netplay and the
Captain Falcon asset extractor, and uses SDL2 with OpenGL ES 2.

## Status

- All ROM-independent code compiles for ARM64. The only symbols missing at link
  time are the ones generated from the ROM.
- With stand-ins for those symbols the program links and starts under QEMU.
- **Not done:** a build with real game code, anything on a real device, the
  320x170 view, the key layout, and `.deb` packaging.

## Setup

On 64-bit Debian or Ubuntu, with git submodules checked out:

    git submodule update --init --recursive snesrecomp recomp-ui
    sudo apt install cmake ninja-build gcc-aarch64-linux-gnu g++-aarch64-linux-gnu

## Speed test (no ROM)

    cardputer-zero/build.sh bench
    scp cardputer-zero/build/bench/cz-engine-bench USER@DEVICE:
    ssh USER@DEVICE ./cz-engine-bench

It times the emulated graphics and sound hardware and the scale to 320x170 on
one core, with synthetic data. It does not time game code, the title's own
renderer, SDL or the panel. Timings under QEMU say nothing about the device.

## Game build

Needs Rust, Python 3, the ARM64 SDL2, OpenGL ES, OpenGL and zlib development
packages, and your own US ROM. Not yet tried with a real ROM.

    cardputer-zero/build.sh game /path/to/smw.sfc

The result contains code compiled from the ROM. Keep it to yourself: do not
publish it or a package containing it.
