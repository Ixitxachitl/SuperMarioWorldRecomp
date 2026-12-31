# CardputerZero port (work in progress)

Targets the M5Stack CardputerZero: 64-bit ARM Linux on a quad Cortex-A53 at
1 GHz, with a 320x170 panel. The older ESP32 Cardputer cannot run this.

The build variant is `title-cardputer-zero.json`. It leaves out netplay and the
Captain Falcon asset extractor, draws with SDL2 in software, and has its own mod
list in `mods/`: widescreen and co-op, both off.

## Status

- All ROM-independent code compiles for ARM64. The only symbols missing at link
  time are the ones generated from the ROM.
- On a real device, played in the wider view, the game runs at 98% of full speed
  including loading, with half the frames under 5.3 ms of work. The panel takes
  about 18 ms for a picture that changes everywhere, less for a part of one. The
  game does not wait for it.
- The longest pauses are loading. A real SNES stops for 0.8 to 1 second there;
  this takes 0.5 to 1.6 seconds.
- The launcher entry, a USB SNES controller and a Bluetooth 8BitDo SN30 Pro work
  on the device.
- If another program still has the panel, as shortly after the system started,
  the game takes it over once it is free.
- One core runs the game. The others run the sound chip, draw the picture and
  feed the panel. `SNESRECOMP_SOUND_THREAD=0` and
  `SNESRECOMP_DRAW_ON_GAME_THREAD=1` turn the first two off for comparison.
- Drawing runs at a lower priority than the game and its sound, on two threads.
  When the processor is busy, pictures are skipped before sound is.
- SDL queues one picture less than usual, which shows a button press about 21 ms
  sooner. `SDL_VIDEO_DOUBLE_BUFFER=0` restores the queue.
- **Not done:** `.deb` packaging.

## Setup

On 64-bit Ubuntu 24.04, including WSL on Windows:

    git clone --recursive https://github.com/Ixitxachitl/SuperMarioWorldRecomp ~/smw
    cd ~/smw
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
`build/smw-cardputer.tar.gz`. Unpack it in the home folder on the device.
Unpacking a newer one over it keeps saves, settings and keys.

- `./play.sh` starts the game.
- `./install-launcher.sh` adds it to the stock launcher; `remove` undoes that.
- `./run-test.sh screen` times 3000 frames; add `wide` for the wider view.
  It only sees the title screen and its demo.
- `./run-test.sh play` times your own play. Hold Esc to end it. It also lists what the slow frames spent their time on.

| Key | Action |
| --- | --- |
| `W` `A` `S` `D` | Move |
| `K` | Jump (B) |
| `J` | Run, grab (Y) |
| `L` | Spin jump (A) |
| `I` | X |
| `Q` / `E` | L / R |
| `Enter` / `Space` | Start / Select |
| `V` | Next view: filled, wider level view, original shape |
| `H` | Next screen: both, HDMI only, built-in |
| `F` | HDMI: window or full screen. Without HDMI: frame rate on or off |
| `Esc` held for 1 second | Quit |

The keys, apart from `V`, `H`, `F` and `Esc`, are in `keybinds.ini`.

A USB controller works without setup. The wider view shows more of a level
instead of stretching it; the title screen and maps stay in their own shape. It
also keeps more enemies busy than a real console has time for, so in this view
levels do not slow down as they would there. The other views do, like the console.

Over Bluetooth, button presses can come up to 0.1 seconds late while the Wi-Fi
saves power, as both use the same radio. To turn that off:

```sh
printf '[connection]\nwifi.powersave=2\n' | sudo tee /etc/NetworkManager/conf.d/99-wifi-powersave-off.conf
sudo /usr/sbin/iw dev wlan0 set power_save off
```

The launcher itself only knows the keyboard. `launcher-pad/` adds controllers to
it without changing it: copy that folder to the device and run `./install.sh`
there. The D-pad or left stick moves, A or Start opens, B goes back. In a program
that reads the controller itself it only watches the Home button, which closes
the program if the launcher started it. Save in the game first.

HDMI is shown by a second program, `smw-hdmi`. Full screen pauses the desktop
and gives small pictures straight to the display hardware, which enlarges them.
The desktop comes back, with its programs still open, when the game leaves full
screen or ends, and its taskbar is started again, because it can stay away
otherwise. If the log says pausing is not allowed, run
`./hdmi-screen.sh allow` once; `forbid` undoes it. Without that, and with `F`, the
game is a window on the desktop. If the helper stops, its window is closed or the
cable is pulled, the game goes on with its own panel. The game reads the keyboard
itself, so it also gets keys typed into other windows.
The helper stays loaded, so only the first switch takes a moment. With HDMI
alone, sound moves to the HDMI screen if that says it can play it
(`hdmi-sound.sh`); otherwise it stays on the device. Have the screen on when
the game starts: if the sound system found no HDMI output, the game makes it look
again then, by restarting `wireplumber` once per boot.

The archive contains the ROM and code compiled from it. Keep it to yourself: do
not publish it or a package containing it.

## ROM hacks

A hack is converted to a program of its own, like the game. It needs your own
unchanged US ROM and the hack, as a `.bps` or `.ips` patch or an already patched
`.sfc`:

    cardputer-zero/build.sh hack /path/to/smw.sfc "/path/to/My Hack.bps"

This writes `build/smw-hack-my-hack.tar.gz`, with its own folder, saves,
settings and launcher entry on the device. A name after the hack's path replaces
the one taken from the file name.

- The engine runs a hack step by step like the console, as nothing can be assumed
  about its code. That takes more time than the game itself does, there is no
  wider view, and big hacks may not reach full speed.
- Code that the converter does not find runs in the engine's interpreter, which is
  slower. `./run-test.sh record` plays the game and lists such code in
  `recorded.json`. Copy that file to the PC and build again with
  `build.sh hack ROM HACK "" recorded.json`; earlier lists are kept.
- The sound chip and the drawing run on processor cores of their own. If a hack
  is still slow, `./run-test.sh profile` lists what its time goes to.
- While a hack waits for the next frame, the engine skips ahead. It also takes
  interrupts slightly less exactly than it could; `SNESRECOMP_BEAM_EXACT=1` before
  a command turns the exact rules on, which is much slower.
- While a hack sends music to the sound chip, the engine goes straight to the
  chip's next answer instead of asking thousands of times a frame. The result is
  the same to the clock; `SNESRECOMP_PORT_WAIT=0` turns it off for comparison.
- Code for the SA-1 chip is always interpreted. ExLoROM hacks are not supported.

Do not publish a converted hack: it contains the game and the hack author's work.
