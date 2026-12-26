# Source of the port

The PS Vita side of the port. The game's code comes from
[r4dius's outrun2-decomp](https://github.com/r4dius/outrun2-decomp): the build script downloads the exact commit this was made for
and applies the patches in `patches/r4dius`. There is no game data here, and none is needed to build.

## Building

You need [VitaSDK](https://vitasdk.org) with its packages (vitaShaRK, SceShaccCgExt, math-neon, libvorbis, libogg and taiHEN),
`git`, `cmake`, `ninja` and `python3`.

```sh
export VITASDK=/usr/local/vitasdk
./build.sh
```

The result is `build/vita-launcher/or2-vita-launcher.vpk`. It took 14 minutes on a Mac with `JOBS=8`, because a few
files of the decompilation are very large. The compiler can use more than 1 GB for one of them: if you run out of memory, use `JOBS=2 ./build.sh`.

The released VPK was also optimised with a profile recorded on a Vita, which is not included, so your build will not be the same
file. A build from this folder ran a short race on a Vita at the same average speed as the release.

## What is where

| Folder | Contents |
| --- | --- |
| `ports/vita/source` | Graphics, sound, controls, clock and start of the game on the Vita |
| `ports/vita/launcher` | The main program and its build file |
| `ports/vita/tests` | Tests that run on a computer |
| `ports/vita/tools` | Scripts used by the build and the tests |
| `patches/r4dius` | Changes to outrun2-decomp, applied in order |
| `../vitaGL` | The modified vitaGL; see its `CHANGES.md` |

Some build options (`OR2_VITA_LIBPERF`, `OR2_VITA_GPU_TIMING`) are for measuring and need libraries that are not here. The build does not use them.

Tests, on a computer, after `build.sh` has prepared the sources:

```sh
cmake -S ports/vita -B build-tests -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-tests
ctest --test-dir build-tests
```

## Terms

outrun2-decomp allows use, modification and redistribution with credit, subject to the licences of the projects it is based on.
vitaGL has its own licence, the LGPL. The licences of the other libraries are in `ports/vita/licenses`.
