# OutRun 2006: Coast 2 Coast for PS Vita

An unofficial native port of the PC game to the PS Vita, built on
[r4dius's outrun2-decomp](https://github.com/r4dius/outrun2-decomp). It is not an emulator.

**This is a beta.** The start of a race runs well on a real Vita, but nobody has played the whole game on it yet.

## You need

- A PS Vita that runs homebrew (HENkaku / Ensō) and [VitaShell](https://github.com/TheOfficialFloW/VitaShell/releases). PS TV has not been tried.
- `libshacccg.suprx` on the console. Many ports use it, so you may already have it; if not, follow
  [this guide](https://samilops2.gitbook.io/vita-troubleshooting-guide/shader-compiler/extract-libshacccg.suprx).
- Your own **Steam** copy of *OutRun 2006: Coast 2 Coast*. The disc release and modified executables do not work.
  `OR2006C2C.EXE` has the SHA-256 `4876712f501640951d892069db826e431aede3e4ab87686fc1d556e26df9fec1`.
- 1.1 GB free on `ux0:`, or 2.2 GB if you extract the ZIP on the console.

## Installing

1. Download `OutRun2-Vita.vpk` from the [releases](https://github.com/frangarcj/outrun2_vita/releases) and install it with VitaShell.
2. On your computer, open **<https://frangarcj.github.io/outrun2_vita/>**, choose the folder of the game (in Steam:
   right-click the game, *Manage*, *Browse local files*) and save the ZIP. Your browser builds it: nothing is uploaded.
3. Copy the ZIP to `ux0:` and extract it there with VitaShell. You can also extract it on the computer and copy its `data` folder to `ux0:`.
4. Check that this file exists: `ux0:data/outrun2-vita/game/OR2006C2C.EXE`.
5. Open the game from its bubble. The first start is slower than the rest.

If something is missing, the game says what it is and where it goes.

## Controls

| Button | Driving | Menus |
| --- | --- | --- |
| Left stick or D-pad | Steer | Move |
| ✕ | Accelerate | Accept |
| ○ | Brake | Back |
| L / R | Gear down / up | |
| □ | Change view | |
| START | Pause | |

## Speed

Measured on one real Vita, over the first 45 seconds of one race, with the picture drawn at 720×408:

| Clocks | Average |
| --- | --- |
| 444 MHz, no plugin | 59.5 FPS |
| 500 MHz, with PSVshell | 59.8 FPS |

Five longer runs of the same race, until about two minutes in, averaged 59.6 FPS at 444 MHz.

The game asks for 444 MHz by itself, so you do not need a clock plugin. The first race after installing stutters (55 FPS on
average at 500 MHz), because the console prepares and saves the graphics as they appear. That may happen again on new courses. Other
courses have not been measured.

## Reporting problems

Please open an [issue](https://github.com/frangarcj/outrun2_vita/issues) saying what you were doing, on which course and with
which car, your model of Vita and whether you use a clock plugin. Attach `ux0:data/outrun2-vita/state/launcher.txt`; it is written
again at every start, so copy it before you open the game again. Your saved games are in `ux0:data/outrun2-vita/state/SaveGame/`: keep a copy.

## What is here

- `web/`: the page that builds the data.
- `port/`: the source code of the port, with [how to build it](port/README.md).
- `vitaGL/`: the modified vitaGL that the port uses, with [its changes](vitaGL/CHANGES.md).

There is no game data here or in the releases.

To try the page on your computer: `python3 -m http.server -d web`, then open <http://localhost:8000>. Its tests:
`node --test web/test/*.mjs`, with `OR2_GAME=/path/to/the/game` to try a real copy too.

## Credits

- [r4dius](https://github.com/r4dius/outrun2-decomp) and the contributors of outrun2-decomp, the project this port is built on. It credits
  [OutRun2006Tweaks](https://github.com/emoose/OutRun2006Tweaks) by emoose.
- [vitaGL](https://github.com/Rinnegatamante/vitaGL) and [vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK) by Rinnegatamante (LGPL),
  math-neon by Lachlan Tychsen-Smith, libogg and libvorbis by Xiph.Org, and [VitaSDK](https://vitasdk.org). Their licences are inside the VPK.
- The page uses [client-zip](https://github.com/Touffy/client-zip) (MIT).

OutRun is a trademark of SEGA. This project is not affiliated with SEGA or Sumo Digital.
