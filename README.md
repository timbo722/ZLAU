# ZLAU

*The Legend of Zelda: Link’s Awakening* (Nintendo Switch, 2019) running on the Wii U. The game’s code is translated ahead of time into a program the Wii U can run itself.

**It is unfinished.** There is no download, and the game has not been played from start to finish.

**No game files are included.** There is no game code, art, music or keys here. You need your own copy of the game.

## What works

**Tested on a real Wii U**

- The opening movie, the title screen and the file menu
- Walking around, going into houses, picking up the sword, and the menus
- Saving, loading and sound
- Playing on the GamePad

**Tested only in the Cemu emulator**

- 105 places across the game load and show without a crash (one spot in each)

## Known problems

- **Freezes:** test runs have frozen with a black screen. The likely cause is fixed, but longer play still has to show whether others are left.
- Busy places like Mabe Village are slow, and loading takes long.
- Some textures are softer than on the Switch.
- HOME closes the game instead of pausing it.
- Amiibo don’t work.
- Most of the map, the bosses and most cutscenes are untested.

## Speed

| Place | Speed (real Wii U) |
| --- | --- |
| Dungeon room | 30 fps |
| Overworld | 29 fps |
| Mabe Village | 23 fps |
| Outdoors | 18 to 28 fps |

The goal is a steady 30 fps.

## Building

**ZLAU can’t be built from this repository alone yet.** It still needs lists made in our own test runs. A builder program is planned.

The steps we run, on Windows with Linux (WSL) for step 2, start from the `exefs` and `romfs` folders of your own copy (version 1.0.1):

1. Game code into C: `tools/m5/gen.sh`
2. Shaders and textures: `tools/m6/all.sh`, `tools/m6/textures.py`
3. Movies: `tools/m6/movies.py`
4. Wii U program: `tools/m5/wiiu.py`
5. SD card: `tools/m5/sdcard.py`

Each has been run on one PC, but never all in a row from a fresh copy.

## FAQ

**Is this an emulator?** No, this is a recomp project. The game’s code is converted ahead of time. Only functions that don’t fit in the program are read one by one while you play.

**Can I download it?** Not yet. A release won’t contain the game: you will build it from your own copy.

**Can I use an NSP or XCI file?** No. Those are encrypted, and ZLAU never asks for keys.

## Credits and license

ZLAU builds on [switch-wiiu-recomp](https://github.com/Nikita56792/switch-wiiu-recomp) by Nikita56792 (GPL-3.0) and on [ZLAA](https://github.com/timbo722/ZLAA) (MIT). Shaders are compiled with [CafeGLSL](https://github.com/Exzap/CafeGLSL). Everything else is listed in [CREDITS.md](CREDITS.md).

Licensed under [GPL-3.0](LICENSE). This is an unofficial fan project with no connection to Nintendo.

**ZLAU was written with AI.** Almost every line of code and documentation here came from AI. I direct the project and test it on a real Wii U. If AI-written software isn’t something you want to use, that’s completely fair, and this project probably isn’t for you.
