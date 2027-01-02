# Parasite Eve for New Nintendo 3DS: build kit

This kit builds a native New 3DS version of Parasite Eve that plays from your own
US discs. It downloads the public source of
[khasinski/parasite-eve-pc](https://github.com/khasinski/parasite-eve-pc), adds a
3DS layer, and makes a `.3dsx`.

**Ready-made versions** (`.cia` and `.3dsx`) are on the [Releases page](https://github.com/rula-commits/Parasite-Eve-3DS/releases),
with khasinski's permission. You still need your own US discs: no game data is included
there or here, so please do not ask for it. With a ready-made version, go straight to [Play](#play).

This is version "test 31". It has been tested in an emulator only, not yet on a
console; the HD textures of test 23 did run on one. It has not been played from start to finish yet.

![The touch screen: map, fight, save slots, and camera mode](docs/touch-screens.png)

*Shown with made-up letters and window art. In the game, they come from your discs.*

## What it does

- Uses both screens. The touch screen shows a map while you explore, gauges and
  large buttons in fights, and the game's own menus to tap.
- Draws a sharper picture (640x448, shrunk to the screen), with finer letters for
  English text.
- Draws characters and their shadows finer than whole dots, so that they wobble less.
- Shows depth with the 3D slider up.
- Shows up to 60 pictures a second by drawing one halfway between each two. The
  game itself still runs at 30.
- Shortens black fades of up to one second, as around doors, to half.
- Saves anywhere while you can walk, in five slots.
- Has a camera mode that freezes the game and looks around.
- Adds optional extras, all off at first.

## Build

You need a New 3DS or New 3DS XL with Luma3DS and the Homebrew Launcher.

**Windows**

1. Install [devkitPro](https://devkitpro.org/wiki/Getting_Started) with its
   default folder, `C:\devkitPro`.
2. Double-click `build.bat`.

**Linux and macOS**

1. Install devkitPro with the `3ds-dev` group, Python 3, and Git.
2. Run `python3 build.py`.

The result is `out/parasite-eve.3dsx`.

**A `.cia` for the HOME Menu (optional)**

1. Download `makerom` from [Project_CTR](https://github.com/3DSGuy/Project_CTR/releases)
   and put `makerom.exe` (on Linux and macOS `makerom`) next to `build.py`.
2. Build as above. `out/parasite-eve.cia` appears beside the `.3dsx`.
3. Install it with FBI. It uses the same `sdmc:/parasite-eve/` folder and the same saves.

The `.cia` is for New 3DS only. It has run in an emulator, not yet on a console. If you
share what you build, add the licences of its parts (see Licences).

The kit has been built on Linux with libraries compiled from devkitPro's public
source, using GCC 13 and GCC 15. GitHub also builds it after every change with
devkitPro's own packages, on Linux and, through `build.bat`, on Windows.

## Play

1. Copy `parasite-eve.3dsx` to `sdmc:/3ds/`, or install `parasite-eve.cia` with FBI.
2. Create the folder `sdmc:/parasite-eve/`.
3. Copy the `.cue` and `.bin` files of both of your US discs into it. Keep the
   file names, because each `.cue` names its `.bin`. CHD files do not work here.
4. Start it from the Homebrew Launcher, or the `.cia` from the HOME Menu.

Sound needs `sdmc:/3ds/dspfirm.cdc`, which the DSP1 app makes from your own
console. Without it the game should run silently.

| 3DS | PlayStation |
| --- | --- |
| B, A, Y, X | Cross, Circle, Square, Triangle |
| L, R, ZL, ZR | L1, R1, L2, R2 |
| Circle pad, D-pad | Left stick, D-pad |
| L + R + ZL + ZR + START + SELECT | Title screen (the game's own shortcut) |
| Options, then Quit game | Quit |

The opening movie is skipped. To see it, put an empty file named
`show-intro.txt` in `sdmc:/parasite-eve/`.

## The 3D screen

Push the 3D slider up. Characters, painted foreground pieces, the floor, and text
then stand at different depths. The rooms are paintings, so walls and furniture stay
flat. The sharp picture is off while 3D is on, because the screen cannot do both, and
it comes back when the slider is down. Movies have no depth.

## Camera mode

Tap Camera while exploring, in a fight, or when someone asks you a question. In other
scenes, push the C-Stick for a third of a second. The game freezes, and you can look around.

| Control | What it does |
| --- | --- |
| Circle Pad | Turn around a character, higher or lower |
| C-Stick, D-pad | Move the view |
| L, R | Zoom out and in, up to six times |
| A | Go on by one frame. Hold it to go on slowly |
| X | Hide or show text and gauges |
| Y | Save a picture in `sdmc:/parasite-eve/pictures/` |
| SELECT, START | Turn around someone else, start again |
| B | Back to the game |

The rooms are paintings, so only the characters turn. Effects, such as flashes, always
face you. In a room the size of the screen, the view can move only after you zoom in.
Pictures are 640x448, or 320x224 with 3D on.

## The map

Slide the map to move it, and tap + or - to change its size. Tap it to go back to Aya.
It also goes back by itself when you walk on.

## Saving anywhere

Tap Save, load while exploring to use one of five slots. On the title screen, tap
Load a slot. A slot holds what a normal save holds: loading it starts the saved room
again, and a fight in progress is not kept. While a story scene or a talk is running, the port
refuses to save, because the story could not go on from there. Up to test 21 it did not refuse:
if someone is missing after a load, use an older save. The slots are the files
`quicksave_0.pec` to `quicksave_4.pec` in `sdmc:/parasite-eve/`. A load starts
the room again and puts Aya back where she stood, from the `.pos` file beside each save. The game's own
save points and memory cards work as before.

## Extras

Tap Options, then Extras. These features come from the port's own mods folder.
With all of them off, the game plays as the original.

| Switch | What it does |
| --- | --- |
| Always run | Hold the run button to walk instead |
| Walk and run speed | 1.5x to 2.5x while exploring |
| Skip talking | Hold Y, R, or L to turn pages quickly. Questions still wait for you |
| Speed up scenes | 2x or 3x while you hold the same button |
| Sewer, Chrysler maps | Maps that fill in as you explore. Tap the map to see the room instead |
| Hidden item sparkles | A glint near hidden items and passages |
| Stacks up to 99 | One bag slot holds up to 99 of a medicine or other consumable |
| Key items apart | Key items leave the bag for a list of their own |
| Keep the bag sorted | Sorts the bag by itself |
| Random fights | Two times, four times, at every chance, or none |

Maps, stacks, and key items are kept with your saves. **Copy
`sdmc:/parasite-eve/memory-cards/` somewhere safe before you first use them.**

## Steadier characters

The PlayStation put every corner of a character on a whole dot, which made them
wobble. This version keeps sixteenths of a dot. To see the characters as they were,
put an empty file named `whole-dots.txt` in `sdmc:/parasite-eve/`.

## HD textures

A DuckStation texture pack for Parasite Eve can replace the textures of characters,
objects and rooms. This kit contains no such pack.

1. Extract the pack on a computer.
2. Open `tools/hd-textures.html` from this kit in Chrome or Edge, and choose the
   pack's folder. Do the quick check first.
3. Copy the files that it makes to `sdmc:/parasite-eve/hd/`.
4. Play for a few minutes. Options shows how many textures were replaced, for
   example "HD: 12", and `log.txt` has the details.

Pictures are used if their names start with `texpage-P4`, `texpage-P8`, `texupload-P4`,
or `texupload-P8`. The page lists the others. A texture appears after a moment, and some keep their original look, because their colours must fit exactly.
The game keeps each room's original brightness and tint, also when the pack is a little darker.
The files of a large pack can take up to 2 GB on the SD card.
To switch it off, rename the folder `hd`.

## If something goes wrong

Open an issue with these files from `sdmc:/parasite-eve/`:

- `log.txt`: speed figures and events (`log-1.txt` and `log-2.txt` are the runs before)
- `crash.txt` and `messages.txt`: written when the game stops with an error
- `stuck.txt`: written when the game freezes for six seconds
- `chip.bin`: written when the graphics chip stops answering

After a screen full of text, also send the newest file in `sdmc:/luma/dumps/arm11/`.
Never send disc files.

## What is in the kit

| File | Job |
| --- | --- |
| `build.py` | Downloads, patches, compiles, and packs |
| `scripts/sources.py` | Lists the files to compile |
| `scripts/make_loop.py` | Cuts the main loop out of the downloaded source |
| `port/gpu_3ds.c`, `port/ps1.v.pica` | PlayStation graphics on the 3DS graphics chip |
| `port/hd_3ds.inc` | Finds and shows HD textures |
| `port/letters_3ds.inc` | The finer letters, drawn from Roboto Slab |
| `port/art_3ds.inc` | The finer menu labels and fight numbers, drawn from Roboto Slab and Roboto Condensed |
| `cia/` | Settings, icon, and banner of the `.cia` |
| `tools/hd-textures.html` | Makes a DuckStation pack ready for the 3DS, in a browser |
| `port/plat_3ds.c` | Clocks, threads, sound, buttons, and log |
| `port/spu_3ds.inc` | Makes the game's sound in a fraction of the time |
| `port/sdl_3ds.c` | The few SDL functions that the game calls, so that SDL itself need not be built |
| `port/depth_3ds.c` | How far away each shape is, for the 3D screen |
| `port/touch_3ds.c` | Touch screen in the style of the game's windows |
| `port/camera_3ds.c` | Camera mode |
| `port/fine_3ds.c` | Places the characters finer than whole dots |
| `port/place_3ds.c` | Keeps where Aya stands, beside each save slot |
| `port/extras_3ds.c` | Switches for the port's optional features |
| `port/mdec_3ds.c` | Fast movie picture decoder, on two processor cores |
| `port/disc_3ds.c` | Disc reads with a cache and read-ahead |
| `port/main_3ds.c` | Finds the discs and starts the game |
| `port/selftest_3ds.c` | Checks the renderer, movie decoder, and disc reads without game data |

The kit always downloads the same revision of the port, `adea150`, and the
revisions of PsyZ and SDL that belong to it.

## Licences

- The files in this kit are under the [MIT licence](LICENSE).
- [parasite-eve-pc](https://github.com/khasinski/parasite-eve-pc) has no
  open-source licence. khasinski has agreed to 3DS builds being published here.
- PsyZ, which the port uses, is under MPL 2.0, and so is `port/spu_3ds.inc`, which
  builds on it. PsyZ's `decomp` folder is MIT, and its own licence file names parts without a licence.
- The finer letters, labels, and numbers are drawn from the fonts Roboto Slab and
  Roboto Condensed, which are under the Apache License 2.0.
- SDL, libctru, and citro3d are under the zlib licence.
- The HOME Menu banner uses the model of bannertool, under its [MIT licence](cia/LICENSE.bannertool.txt).
- Parasite Eve belongs to Square Enix. This project is not connected with
  Square Enix, Nintendo, or the authors of the port.

Thanks to khasinski and the port's contributors, and to devkitPro. The idea of keeping
busy textures in video memory comes from [CitroGX](https://github.com/EstebanPdN/CitroGX)
and its measurements; none of its code is used.
