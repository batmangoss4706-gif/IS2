# IS2: a PS2 emulator for iPhone, built from scratch

This is the start of a PlayStation 2 emulator that runs on an iPhone **without JIT**,
so it needs no StikDebug, no debugger tricks, and works on iOS 26.

## What works today

- **The PS2's main CPU (the Emotion Engine / R5900), as an interpreter.** Integer,
  64-bit and 128-bit registers, delay slots and "likely" branches, unaligned loads,
  the R5900's three-operand multiply and second multiply pipeline, the common
  128-bit multimedia (MMI) instructions, and the single-precision FPU.
- **Memory map:** 32 MB RAM with its mirrors, 16 KB scratchpad, optional BIOS ROM.
- **ELF loading:** loads homebrew and also the main executable of a game disc
  (`SLUS_xxx.xx` / `SCUS_xxx.xx`).
- **Game discs:** opens your own `.iso`, raw `.bin`, `.chd`, `.cso` and `.zso` disc images (DVDs over 4 GB too)
  and unpacks games in `.zip`, `.7z` and `.gz` files,
  reads the ISO9660 file system, finds the boot file in `SYSTEM.CNF`, and loads the
  game's main program from the disc. The image is read on demand, never loaded whole.
- **Mods:** patches (`.xdelta`, `.ppf`, `.ips`) make a new disc from your own copy of a game, and codes in
  `.pnach` files change a game while it runs: hold a game on the shelf and choose Mods.
- **Save states:** the clock button in the bar at the top keeps a game exactly as it is at that moment, as often
  as wanted; from there, or by holding the game on the shelf, it goes back to any of them.
- **Covers all the way round:** a picture of a whole sleeve (back, spine and front in one) is cut into its three sides.
  The box pulled off the shelf can be spun all the way round; a tap turns it over.
- **The case up close:** the magnifying glass beside the box (or a pinch) brings it closer: zoom in to read it, open it,
  take the disc out and spin it. Its underside is worked out from the light in the room (`DiscOptics.h`): silver for a DVD,
  blue for a CD.
- **Manuals:** a PDF of a game's manual lies in its case under the clips. Tapped, it comes out and its pages turn like paper;
  two side by side when the phone is held sideways. Scans of two pages at once are cut apart. The app comes without any:
  add one from Files, or type the address of a page that lists them into Settings, and the game's own is found by its name.
- **Disc labels:** a photo or scan of a disc can be put on a game's disc. The app finds the disc's edge in it, and the paper's
  edge and folds in a cover; what it found can be moved, sized and turned by hand before it is used and again later.
- **Achievements:** from [RetroAchievements](https://retroachievements.org), with an account there (casual mode). They
  pop up while playing; the Trophies tab has every game's list, and so has each game on the shelf. Uses their library
  rcheevos (MIT, `third_party/rcheevos`).
- **The full set of R5900 128-bit multimedia (MMI) instructions.**
- **Kernel calls done in C++** for program start-up (SetupThread, SetupHeap, FlushCache, Exit).
- **iPhone app:** picture display, on-screen D-pad/buttons, Bluetooth controllers
  (DualSense, DualShock 4, Xbox, Backbone…), an "Open ELF" file picker, and a log.
- **A demo game** (`demo/demo.c`): a paddle-and-ball game compiled to real MIPS code and
  run by the emulated CPU. It starts automatically when the app opens.

Tested: a CPU test program compiled with clang gives output identical to the same
program run natively, in both 32-bit and 64-bit-register builds. A separate unit
test covers the R5900-only instructions. Desktop speed: about 200 million PS2
instructions per second on one core.

## What doesn't work yet (so commercial games won't boot)

A game also needs the parts below. A game's ELF will load, then stop with a message
naming the first missing piece.

| Part | What it does | Status |
|---|---|---|
| IOP + SIF | second CPU that handles discs, memory cards, controllers, sound | not started |
| CD/DVD + ISO reading | load game data | **done** (the game can't request reads itself until the IOP exists) |
| GS (Graphics Synthesizer) | all 3D graphics; would be drawn with Metal | not started |
| VU0 / VU1 | vector units used for 3D maths | not started |
| DMA, timers, interrupts | hardware plumbing | not started |
| BIOS boot | needs your own BIOS dump | loading supported, booting not yet |
| SPU2 | sound | not started |
| Static recompiler | translates one game's code ahead of time, for speed | planned |

## Get it on your iPhone (no Mac needed)

1. Create a free GitHub account and a new **private** repository. Upload everything in
   this folder (drag the files into "Add file → Upload files", keeping the folders).
2. Open the repository's **Actions** tab. The "Build iPhone app" job runs by itself
   (or press **Run workflow**). It builds on GitHub's Macs, runs the tests, and takes
   about 5–10 minutes.
3. When it's green, open the run and download **PS2Mobile-unsigned-ipa**. Unzip it to
   get `PS2Mobile-unsigned.ipa`.
4. On your Windows PC, install **Sideloadly**, plug in your iPhone, drag in the .ipa,
   enter your Apple ID and press Start. Sideloadly signs the app with your Apple ID.
5. On the iPhone: Settings → Privacy & Security → turn on **Developer Mode** (it
   restarts), then Settings → General → VPN & Device Management → trust your Apple ID.

With a free Apple ID the app has to be re-signed every 7 days (just run Sideloadly again).

## Testing games on your Windows PC (saves sideloads)

Every GitHub build also produces **PS2Mobile-Windows-Tester** (in the same Artifacts
box as the .ipa). Unzip it and drag a game `.iso` onto `run-game.bat`. It runs the
same emulator core as the iPhone app and saves what happened to `log.txt`.

## Desktop testing (Windows with WSL, Linux, or Mac)

```
cmake -S . -B build && cmake --build build
./build/r5900_unit
./build/ps2run tests/bin/cputest.elf
./build/ps2run tests/bin/gstest.elf --frames 120 --ppm frame.ppm
```

`sdk/build.sh out.elf yourprogram.c` builds new homebrew with plain clang (Linux/WSL).

## Layout

- `core/` the emulator (portable C++17, shared by desktop and iPhone)
- `ios/` the iPhone app (SwiftUI + an Objective-C++ bridge); `project.yml` describes it for XcodeGen
- `sdk/` start-up code and a tiny API for homebrew
- `demo/` the demo game, `tests/` CPU tests
- `.github/workflows/build-ios.yml` the cloud build

## Legal

Use only a BIOS and games that you dumped from your own PS2 and discs. None are included.
