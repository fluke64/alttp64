# A Link to the Past for Nintendo 64

A native port of the game to the Nintendo 64, made with **Claude** and powered by libdragon. You build the N64 ROM locally on your device,
from your own USA copy of the game, in one of two ways:

- **In your browser**, with the [alttp64 builder](https://fluke64.github.io/alttp64/)
- **From the command line**, with a Python script

The repository does not include any game assets.

## Why on earth does this need 8MB of RAM?
The N64 lacks the handy dedicated hardware the SNES had for drawing sprites, tilemaps, and backgrounds. What this boils down to is that we need a boatload more RAM to store unpacked background layers that are digestible for the N64 CPU and RCP at the brisk 16.67ms pace we all expect. The extra RAM was chosen to secure a more consistent framerate.

## Controls

| N64 | Does |
|---|---|
| Stick or D-pad | walk |
| B, A | sword, action |
| C-down | the item |
| C-up | map |
| Start | item menu |
| Z | save and quit |
| L, R, (if using SNES item switching, can also use C-left, C-right) | the item before, the next one |

Start also skips the intro at any moment.

## Options

OPTIONS is on the file select, harboring some minor QoL tweaks and enhancements. The first choice of each is the default.

| Option | Choices | Does |
|---|---|---|
| Item switching | SNES, N64 | SNES: one item, on C-down. N64: three, on C-down, C-left and C-right; L and R change the one on C-down for both modes |
| Link's hair | Original, Auburn | the color of Link's hair. |
| Low health beep | On, Off | the beep when few hearts are left |
| Reduce flickering | Yes, No | softens the bright flashes on the title screen and other areas |
| Rumble Pak | Off, On | shakes on blasts, hits, spin attacks and pegasus dashes into a wall |
| Display | 4:3 N64, 4:3 SNES, 8:7 SNES | 4:3 N64: square pixels and a wider view of the world. 4:3 SNES: the shape a SNES has on a TV. 8:7 SNES: square pixels |

## Build the N64 ROM

To play on a real N64, you need the Expansion Pak. Either build method below makes the same `alttp64.z64`.

### In your browser

1. Open the [alttp64 builder](https://fluke64.github.io/alttp64/).
2. Drop your ROM on it: `.sfc`, `.smc` or a `.zip` with it inside.
3. Save `alttp64.z64`.

Your ROM never leaves your device. To build offline, download `alttp64_builder.html` from the
[latest release](https://github.com/fluke64/alttp64/releases/latest) and open that instead.

### From the command line

With Python 3.8 or later, Pillow and PyYAML:

```
python tools/make_cartridge.py ENGINE.z64 YOUR_ROM alttp64.z64
```

`ENGINE.z64` is the port without any game data: the first command under [Build from source](#build-from-source) makes it.


## Build from source

You need Linux, or WSL on Windows, with Python 3.8 or later and libdragon installed in `/opt/libdragon` (or `$N64_INST`): its
[toolchain](https://github.com/n64brew/libdragon/wiki/Installing-libdragon), and the library built from the commit in
`third_party/libdragon`. You do not need a ROM: neither file holds game data.

```
tools/build-n64.sh NAME
python3 tools/build_page.py build/n64/NAME/NAME-engine.z64 build/alttp64_builder.html
```

NAME is a name of your choice, a new one for each build. The first command makes the engine, the second puts it into the HTML
file.

| Folder | What |
|---|---|
| `engine/` | the game's logic; `engine/UPSTREAM` says where it comes from |
| `snes64/` | the SNES's picture and sound on the N64's RDP and RSP; it knows nothing of this game |
| `platform/` | what joins the two: the N64 program (`n64/`) and the PC test programs (`host/`) |
| `web/` | the page that makes the N64 ROM; `project.js`, `convert.js` and `licenses.txt` are this project's, the rest fits any |
| `tools/` | build scripts and reports |

## License

This project is under the MIT license (`LICENSE`); `engine/` has its own, also MIT (`engine/LICENSE.txt`).
`web/licenses.txt` has the notices of everything in the N64 ROM.

This is an unofficial fan project, not affiliated with or endorsed by Nintendo. The Legend of Zelda and Nintendo 64 are trademarks of Nintendo.

## Credits

- [zelda3](https://github.com/snesrev/zelda3) by snesrev and contributors: a reimplementation of the game in C, which this port is built on
- [LakeSnes](https://github.com/elzo-d/LakeSnes) by elzo_d: the SNES picture and sound code in zelda3
- [libdragon](https://github.com/n64brew/libdragon) and its contributors: the N64 library and toolchain
