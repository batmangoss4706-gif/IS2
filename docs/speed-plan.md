# Speed plan: reaching 30 fps without rerouting the emulator

Status: stage 1 (EE block engine) implemented and verified here (see "Results so far"). Everything here builds on the existing
native core (EE/IOP/VU interpreters, threaded VU1/GS, Metal GS renderer).

## Where the time goes (last real measurement, Midnight Club 3 title screen, PC tester)

- EE thread: EE interpreter 34%, IOP 13%, picture wait 13%, other 15%, waiting for VU 25%.
- VU thread: VU1 interpreter 46%, GS front end 31% (27% of it waiting for drawing).
- Phone (iPhone 16, before the Metal renderer): ~10 fps; GS 33-50%, VU1 25-37%, EE 18-24%.
- The Metal renderer removes most of the drawing cost; still unmeasured on the phone.
- To reach 30 fps from ~10, the EE and VU1 must both get roughly 2-3x faster after drawing
  moves to the GPU. Neither can be skipped: they run on separate threads and the frame
  waits for the slower one.

## What MC3's EE code looks like (static scan of a RAM snapshot, analysis only)

- Code: 0x100000-0x600000 (~5 MB), about 18,600 functions (counting `jr ra`).
- Instruction mix (static): ALU ~35%, loads/stores ~34% (16% 8-32-bit, 9% 64/128-bit,
  9% FPU loads/stores), branches/jumps ~15%, FPU arithmetic ~7%, NOP ~9%,
  MMI 0.1%, VU0 macro (COP2) 0.05%, COP0 0.06%.
- About 6 instructions per control transfer: blocks are short, so per-block overhead
  (lookup, dispatch, cycle accounting) must be tiny, and block linking matters.
- Hot spots seen in earlier traces were mostly wait loops (0x432D38-0x432D74,
  0x541B40-0x541B58, 0x54C270-0x54C280): idle-loop detection pays off directly.

## Interpreter overheads found in the current EE code (core/src/ee.cpp)

Paid on every instruction today:
1. Watch/diagnostic check at the top of `step()` (`pc == watchTarget_ || watchRetCount_`).
2. Misalignment check and a full `bus.read32(pc)` fetch (RAM range test + memcpy).
3. The decode `switch` (opcode, then funct/sub-op), register-index extraction.
4. `gpr[0] = {}` after every instruction.
5. Cycle accounting per instruction (`cycleFrac8_`, `instructionCount`).
6. `traceCalls`/`callCounts` checks in JAL/JALR.
7. Branches go through `branch()` and the `pc`/`nextPc` delay-slot shuffle.
All of these can be paid once per block instead of once per instruction.

## Stage 1: EE block engine (no JIT, allowed on iOS, testable here)

A "cached interpreter" (the design Dolphin and Mupen use; melonDS describes it as the
first step past a plain interpreter): translate each block once, run it many times.

Design:
- Block = straight-line code from an entry PC to the first branch/jump plus its delay
  slot (branch-likely: delay slot only on the taken path), or to an instruction that must
  end a block: SYSCALL, BREAK, ERET, EI/DI, MTC0, COP0 ops, HLE hook (0x3B), unknown ops.
- Each instruction is pre-decoded into a small record: handler pointer, register indices,
  immediate, precomputed target. Handlers are specialised per opcode (templates) and chain
  with `[[clang::musttail]]` tail calls (direct threading, no central switch).
- Decode-time simplifications:
  - writes to r0 become NOPs (loads with rt=0 still access memory);
  - NOPs and `sll r0,r0,0` disappear;
  - `lui`+`addiu/ori/lw/sw` pairs with a known base become constant-address ops; a
    constant RAM address becomes a direct pointer access with no range test;
  - compare+branch pairs (`slt`/`sltu`/`beq`/`bne` on the result) become one op;
  - the delay slot is placed before the branch resolution in the record list.
- Cycle cost per block is precomputed (`count * cycleRate8`, fractional part carried);
  the budget is tested once per block. Slices may overshoot by under one block (a few
  instructions); interrupts were already only delivered between slices.
- Block lookup: page table indexed by `pc >> 12` (8192 pages for 32 MB RAM, plus
  scratchpad/BIOS) pointing at per-page arrays of block pointers by `(pc & 0xFFF) >> 2`.
  Block exits store a link to the next block once known (taken/not-taken), so the
  dispatcher is skipped on the common path.
- Diagnostics (watch, traceCalls, call counts, profiler PC sampling) switch the CPU back
  to the plain interpreter, which stays as the reference and the fallback.

Code changes (self-modifying code, loaded modules, overlays):
- A bitmap of RAM pages that contain translated code. `Bus::writeFast` RAM path tests one
  bit per store; a hit drops that page's blocks (cheap: one load + test per store).
- Every other path that writes RAM must also invalidate: DMA into RAM (SIF from the IOP,
  any DMA channel with RAM as destination), ELF loading, memory card/disc reads into RAM,
  HLE kernel writes, and the FlushCache syscall as an extra hint.
- Pages invalidated over and over (data next to code) fall back to the interpreter, as
  DuckStation does: it notes in its code cache "Fall blocks back to interpreter if we
  recompile more than 3 times within 15 frames", with manual protection after repeated
  invalidations. PCSX2's equivalent is page protection plus "manual" pages whose blocks
  begin with an integrity check.

Idle loops:
- A block that branches to itself, has no stores, and only reads memory/registers that
  nothing inside the loop changes is a wait loop: skip to the end of the slice (like the
  existing `kIdleStub` shortcut), so the time goes to the other threads.

Verification (here, no game disc needed):
- Lockstep differential harness: load a MC3 RAM snapshot from the uploads folder at
  runtime (never committed), pick entry points (function starts, block starts), fill
  registers with random values, run N blocks with the block engine and the same number
  of instructions with the interpreter on separate copies of RAM; compare all registers,
  HI/LO, FPU, VU0 macro state, PC and every RAM byte. I/O reads come from a deterministic
  mock (value = hash of address); I/O writes are logged and compared.
- Millions of random cases per run, like the hle_unit test for the native string routines.
- Speed: time the same runs (instructions per second) for both engines on the real MC3
  code mix.
- Full-game check later (needs the disc on the PC): identical frames vs the interpreter.

## Stage 2: VU1 block engine

VU1 is the largest single cost on the VU thread. Same idea, per microprogram:
- Pre-decode every instruction pair once per uploaded microprogram (keyed on code
  contents; `codeChanged()` already marks uploads).
- Flag liveness across the program: compute MAC/status/clip only for results that a later
  FMAND/FMEQ/FMOR/FSAND/FSEQ/FSOR/FCAND/FCEQ/FCOR/FCGET/branch-on-flag can read inside
  its 4-cycle window. The current lazy-flag mode only covers the no-sticky-reader case.
- Specialised handlers per upper op and xyzw mask (15 masks), using clang vector types
  (NEON on the phone); fold `.bc` broadcast and ACC forms at decode time.
- Static Q/P/integer-branch delay handling where the schedule is known at decode time.
- Verify the same way: random VU states + real microprograms captured in recordings,
  interpreter vs block engine, every register, flag, data memory byte and XGKICK packet.

## Stage 3 (optional): native ARM64 code with StikDebug

Only after stages 1-2, reusing their decoded records as the input to an ARM64 emitter.
- iOS 26 on TXM hardware (iPhone 16 included) needs the StikDebug "universal" protocol:
  the app asks the debugger through `brk #0xf00d` (command in x16, arguments in x0/x1) to
  prepare its code region; Play!'s implementation reserves the region early at launch and
  reports JIT ready only after the region was actually obtained; writes go through a
  second (RW) mapping made with `vm_remap`. Mark JIT ready only after the prepare and
  detach calls succeed; otherwise use stage 1.
- Needs: `get-task-allow` (sideloaded dev-signed builds have it), StikDebug installed and
  paired, its universal.js script. Re-read StikJIT's INTEGRATION.md and Play!'s PR
  (jpd002/Play--CodeGen#34) for the exact sequence before writing this.
- Emitted instructions can be checked here with `llvm-mc -triple=aarch64` (encodings);
  running them needs the phone.

## Order of work

1. EE block engine + differential harness (stage 1). Measure here.
2. VU1 pre-decoded engine with flag liveness (stage 2). Measure on recordings.
3. Idle-loop detection.
4. One phone build: Metal renderer + stages 1-2 together, with the on-screen breakdown.
5. Decide on stage 3 from the phone numbers.

Rules: game-derived data (RAM snapshots, recordings, microcode dumps) is read from the
uploads folder at runtime and never committed. No pushes/CI until the user says so.

## Results so far

EE block engine (core/src/ee.cpp, "Block engine" section; tests/ee_block_unit.cpp):
- Lockstep against the interpreter: 200,000 random synthetic cases, 200,000 cases on real
  MC3 code from RAM snapshots, 120,000 counting-loop checks: 0 mismatches (registers,
  FPU, VU0, HI/LO, PC, cycle count, all of RAM).
- CI program tests (cputest, n32, kernel, threads, disc, GS) pass with it on.
- Steady-state speed on real MC3 loops: ~3.3x the interpreter (string loop 250 -> 820
  M instr/s); counting delay loops (e.g. 0x541B40) are skipped ahead exactly.
- Pure wait loops that return to the same registers skip to the end of the slice.
- Toggle: PS2_EE_BLOCKS=0, System::setEeBlocks, app button "Blocks/Interp".
- Still to measure: full game (needs the Windows tester build or the phone).

## Where work stopped (2026-12-16)

- Repo moved to github.com/batmangoss4706-gif/IS2 (public). Pushes build only the Windows
  tester (free); iPhone and Metal builds run by hand (Actions -> Run workflow).
- First full MC3 PC test (4760 frames): block engine 104.3 s vs interpreter 101.7 s
  (EE 49.1 s vs 44.8 s) - no gain. Stats: 1.13 G block runs, ~6.9 instr/block,
  76 M interpreter steps (COP1 branches, SYSCALL/JR group, COP0, HLE hooks), 75 k blocks dropped.
- Since then: 8-byte records (was 24), BC1 branches inside blocks, next-block links,
  fix for unaligned stores reaching into a code page. All lockstep tests: 0 mismatches.
- Next: run blocks-only-hidden.vbs in the Windows tester folder (ps2run.exe there is the
  new build, e9deffc), read log_blocks.txt ("EE blocks:" lines, "EE interpreter" time),
  compare with 44.8 s interpreter. If still no gain: profile on the PC (per-block
  overhead vs memory ops), then move on to VU1 (stage 2).

## Video check on PC (2026-12-17, build bca6482)

- EE block engine is now off by default (52.8 s vs 44.8 s interpreter on MC3). Turn on with PS2_EE_BLOCKS=1 or the app button.
- `ps2run --movie-log N` prints EE pc + IPU/DMA state every N frames.
- Intro, no input, 2400 frames: plays correctly start to end of the run (Rockstar logos, title cards, car footage). No freeze. CSC runs 30/s, so the movie keeps real-time pace in emulated time. Host 42 s for 40 s of game.
- Menu/customization background videos decode fine. 9000-frame run with the usual presses: no crash; ended on Buy Vehicles (no mission reached by the script).
- So the phone's intro freeze and mission crash are not reproduced by the core on PC. Suspects: phone build is older than these fixes, app-side pacing/audio, or iOS memory kill. Next: fresh iPhone build (needs the user's OK) and a run to the first mission.
- In menus the EE thread waits on the VU thread 42% of the time; VU1 is the speed bottleneck there.

## Speed work, 2026-12-17 (before the next iPhone build)

- VU1 interpreter: data addresses wrap with a mask instead of `%` (a division per load/store), and the per-op result struct is no longer zeroed. Replay of rec.gfx: VU1 4.3 s -> 3.5 s, pictures byte-identical.
- Callgrind: ~213 host instructions per VU1 instruction pair, spread over decode, flag/delay bookkeeping and odd-operand checks; no single hotspot. Next VU1 step: decode each microprogram pair once (cache keyed by pc, checked against the raw words) and cut per-pair pipeline bookkeeping.
- One-frame slack between the EE and the VU1/GS threads (`PS2_VU_LAG=1`, app button Overlap/Lockstep, default on): vblank waits only for the previous frame's display marker (handled in order on the GS thread); GS_CSR reads take posted events instead of draining. MC3 4760-frame menu run on PC: 103.1 s -> 94.7 s, frames presented 2201 -> 2189, same screenshots.
- On PC the VU thread is now limited by the software rasterizer (GS thread waits for drawing ~44%); the phone uses Metal, so the phone numbers decide what's next.
- Phone diagnostics: full session log per run in Documents/Logs (Share log button), crash files in Documents/CrashLogs, disc reads retried and failures logged.

## Video fix, audio, city (2026-12-21)

- Movie freeze/blocks fixed (DMA: CHCR writes to a running channel only change STR; a chain
  restarted mid REFE/END ends after that data). Intro plays to frame 4500 on PC; phone confirmed.
- Phone audio: WSOLA time stretch (ps2core/audio_ring.h) keeps the pitch when the game runs
  slow. Frame skip now skips whole game frames (MC3 has one display buffer, so it skips nothing).
- City (first race, PC script open-world2.bat): ~30k prims, 5.5 M pixels, ~4 M VU1 pairs
  per game frame. PC runs it at ~25% speed. Recording: city.gfx on the user's PC (not in git).
- Texture cache: textures reused by content hash; a redrawn texture is copied and only its
  changed pages decoded; textures drawn into again and again (MC3 redraws a 512x256 16-bit
  one in ~40 strips per frame) are sampled straight from VRAM (CPU and GPU). City replay:
  27.4 k -> 8.5 k builds, 759 M -> 142 M texels decoded, GS 19.5 s -> 15.4 s. Same pictures.
- GPU path: runs are queued without waiting; the CPU waits only before touching VRAM the
  GPU is still drawing (decodes, uploads, CLUT, display, CPU draws) and when the render
  thread runs out of batches. Each run's textures are capped at 6 M texels (was unbounded:
  the phone hit 2.6 GB). Checked on PC with the Metal kernel run on the CPU and runs
  deferred until the wait (PS2_GPU_EMU_DEFER=1, tools/gpu_emu): same pictures. Not yet
  built or run on a real Metal device.
- VU1 callgrind (garage): ~97 host instructions per pair, spread evenly (decode, flag ring,
  odd-operand checks, branch bookkeeping). Next: pre-decoded microprograms.

## City collapse on the phone fixed in replay (2026-12-22)

- Phone log (GPU on, city): 0.4-0.9 fps, ~2,890 GPU runs and ~2,850 waits per game frame. Cause:
  MC3's speed blur while accelerating (PC script drive-city.bat, `--record-on-sprites`): ~3,000
  8x8 sprites per frame copying the picture's alpha byte, as PSMT8H "1024x1024" textures.
- Fixes: page tracking uses the texels a primitive can really reach (GS::texRegion); indexed
  textures can be sampled straight from VRAM on the GPU; huge high-byte textures always are;
  no flush after VRAM-sampled primitives; runs split at write-after-read hazards too; the CPU
  waits only for the run it depends on (per-page run numbers); Metal packs up to 32 runs per
  command buffer in reused memory chunks.
- Effect replay (40 vblanks): 57,734 -> 3,228 runs, 56,924 -> 930 waits; same pictures.
- Bug found on the way: a queued CLUT load did not protect the palette's page from a direct
  upload. Seen as rare wrong road colours; random timing delays reproduced it (5/16 runs), 0/30 after.
- Still software-checked only (tools/gpu_emu). Real Metal numbers: next phone log.

- Race freeze (2026-12-22, phone + PC): MC3's tyre-sound code (0x268800) wraps a phase with
  x - (int)(x/y)*y and passes it to powf/logf (0x41D0B0), which loops forever on a negative
  number. Rounding to nearest made x/y round up to the next integer now and then. EE FPU and VU0
  now round toward zero (Ps2Rounding in system.cpp); the logf guard stays as a net and logs "[ee] logf(".

## 30 fps push (2026-12-22, second half)

Phone log of build e8939c5 (race finished, 10-20 fps in the city): per game frame ~4 M VU1
pairs (55-84% of a core at 40% speed), GPU waits 32-58 ms, IOP 11-18%, EE 33-59%.

- VU1 (vu_fast.cpp): microprograms are translated once per 16 KB image into chains of
  specialised handlers that tail-call each other (no generated code, so fine on iOS). Flags,
  Q/P latency, the branch's old-integer rule and upper/lower ordering are settled at
  translation. Replays: city 4.49 -> 0.74 s, rec 3.99 -> 0.74, effect 1.77 -> 0.29. MC3 uses
  only ~30 images. A -DVU_VERIFY build runs every program both ways: 440 k runs, 0 differences.
  Unusual code (sticky status flags, branch in a delay slot) falls back to the interpreter.
- EE (ee_fast.cpp): same idea, replaces the old block engine, on by default (app button
  Blocks/Interp, new setting key). Typical compiled loop: ~300 -> ~950 M instr/s on the PC.
  tests/ee_block_unit runs it in lockstep with the interpreter on random code and RAM dumps.
- IOP: MC3's AUDVAG module has a lowest-priority thread that only polls GetSystemTime, which
  burned all 614 k IOP cycles per vblank. Such a thread now gets the time in 0.1 ms steps.
- GPU waits: 90% were 16x16 palette uploads that merely share an 8 KB page with a picture.
  Page hits are now checked block by block (surfOverlap). Draws over a source that earlier
  primitives of the run sample (MC3 shifts a picture sideways in strips) no longer split the
  run: the pages are copied first (GpuRun::snapPages). City: 7,534 -> 1,907 runs, 2,137 -> 458 waits.
- GPU kernel: 8x8 threadgroups first find which primitives touch them (bbox + edges), pixels
  keep colour and depth in registers across primitives, packed state/primitive layouts, bit
  arithmetic for 32/16-bit addressing, no-op alpha tests and blends dropped. Primitive tests per
  city replay: 2,744 M -> 640 M. Same pictures (tools/gpu_emu, 800 random scenes).
  tools/metal/check_shader.py checks the shader with clang; the iPhone build runs Apple's compiler.
- GS front end: uploads by whole rows, VIF unpacks in place: 1.09 -> 0.59 s (city, no drawing).
- The log now has gpu-busy (GPU time), heat (iOS thermal state 0-3), and EE without display waits.
- ARM code can be inspected here: python3 -m ziglang c++ -target aarch64-macos -S.

## Accuracy and heat pass (22 Dec, after the phone log of the 707c3cb build)
- Shards / floating car pieces / wrong light: VU1 `MULq | WAITQ`. WAITQ (and a division while another runs) holds up the whole pair, so the upper half reads the new Q. The last vertex of every strip used the old one.
- Songs dropped after one buffer: a voice's loop address written by software stuck to the next key on (SPU2). Note: in MC3 the D-pad (left/right) changes the song; test scripts that press it make it look like skipping.
- GPU: kernels built per feature set (function constants, `gpuFeatures`), compiled in the background; the display is read out only when the shown buffer changed (MC3: once per two vblanks); texture decodes wait only for drawing that really overlaps; lines and points on the GPU; runs split where memory is drawn with two layouts (`layoutHazard`).
- Checks: `tools/gpu_emu/build.sh` also builds `scene` (random scenes, MIX=1 for mixed layouts); PS2_GPU_EMU_SHUFFLE=1 draws the 8x8 squares in random order like a real GPU.

## Picture and steadiness (22 Dec)
- `GameDisplay` (Metal layer) takes the frames straight from the emulator thread; `DisplayShader.h`: band removal (the game shows 16-bit colour), edge smoothing, edge-aware enlarging, sharpening. Preview on a PC: `tools/display/preview.sh IN.ppm OUT.ppm W H 0.7 full|blocky`. Not yet compiled with Apple's tools.
- Automatic frame skip (`GS::autoSkipped`): whole game frames, found by the copy into the shown buffer; only the main scene and what is made from it is left out. `PS2_BEHIND=1` forces it for tests.
- The app's pacing makes up for late vblanks (up to 66 ms) instead of dropping them.
- Real extra detail would need drawing at 2x: 4x the pixels, so only once the phone log shows the GPU has room.

## Taking turns (22 Dec, evening; phone log of d2efef4, heat 1)
- The automatic skip halved the new pictures (11 a second) while the counter also counted the repeats (22). It only runs now when the GPU has no time left (busy > 92%), and only pictures that differ count as frames.
- City, per game frame: EE 33 ms of work + 11 ms waiting, GPU busy 20 ms. The CPU and GPU took turns:
  - `renderLoop` reported queued batches done all together; now one by one while the next are encoded (`kFly` 6).
  - Uploads (16x16 palettes, small textures) over VRAM in use waited for the GPU: the GPU copies them in itself (`submitBlocks`), and CPU reads of them come from `shadow_`. `PS2_GPU_SHADOW=0` turns it off.
  - The EE may run 3 vblanks ahead of the drawing instead of 1 (`vuLagDepth_`, `PS2_VU_LAG=N`).
- Timing without a phone: `PS2_GPU_EMU_TIME=5` (modelled GPU time, draws nothing) with `PS2_REPLAY_LAG=1 PS2_REPLAY_EE=16.5 PS2_WORKERS=2`; 6-17% less time per frame on two cores.
- The CPU did the same work 1.6-1.8x slower than in the 707c3cb log. Not explained by the code: the log now has the core's real speed, watts, share of fast cores and Low Power Mode.
- Hot phone (thermal state 2+): the picture filter drops to one light pass (`economy`).
- `scene` with UPLOAD=1 tests uploads and palette loads between shapes. Known: UPLOAD=1 MIX=1 seed 6 scene 92 differs by 2 words, with the new path on or off.

## Steady 30 (23 Dec): the EE thread
- Phone log d2efef4: the EE takes ~31 of the 33 ms of a game frame in the city; every wait on top is a dip. The iPhone 16 has two fast cores.
- Threads of the frame's main line have fixed priorities (`ThreadRole`, workpool.h); iOS otherwise takes priority away from the busiest one. The log shows the EE thread's priority and its core's lowest and highest speed.
- `GameDisplay.frameTime`: pictures of a 30 fps game stay up for two refreshes each (`presentDrawable:afterMinimumDuration:`), so bursts are evened out. The log has "pace N of M pictures on time". Game Mode keys in Info.plist.
- Running the real race away from the disc: `PS2_DISC_RECORD=FILE` (tester) keeps the sectors a run reads; the recording then opens like a disc. Repeatable with `PS2_VU_THREAD=0`; compare RAM dumps and `--host-log N`. `--time` is needed for the block engine. Never commit recordings.
- EE per vblank there: 1.66 M instructions, 230 k blocks. Found and fixed: scratchpad writes (70 k per vblank) went the slow way; VU0 macro mode (matrices, clip tests) went through the interpreter (12x faster now; MAC/status flags only if some code reads them).
- Block records are 16 bytes instead of 24 (a branch: 32 instead of 96), and blocks follow jumps, calls and returns. EE time in the driving scene: -30% (VU1 time as the yardstick). `-DEE_EXACT_SLICES` ends the budget where the old blocks did, for comparing; what still differs then are clock readings the game stores (a few cycles).

## Cooler drawing (23 Dec, second log)

The phone log of build 4b832e6: the game runs at 100 % speed, but the GPU is 75-89 % busy (drawing
65-89 %, picture filter 10-20 %) and only 22-29 pictures a second arrive evenly. So the GPU makes
the heat, not the CPU.

- **Tile memory.** Drawing used one compute kernel that read and wrote main memory for every pixel.
  `gs_metal.mm` now draws with the GPU's rasterizer and programmable blending: colour and depth live
  in memoryless tile attachments, are loaded from the emulated VRAM when a pass starts and only the
  changed pixels go back when it ends. The PS2's own rules (edges, depth, blending, formats) run in
  the fragment function, so pictures are the same. Runs that read what they draw, and small jobs,
  stay with the kernel (`rasterParts`). Check: `PS2_GPU_EMU_RASTER=1` with `tools/gpu_emu`.
  Setting: "Cool drawing (3D hardware)".
- **Pictures lost.** Two finished pictures arriving close together: the second replaced the first
  before it was shown. They queue now (three at most).
- **Filter.** Warm (heat 1): two thirds of the resolution. Hot (heat 2): plain blending as well.
- **Log.** The once-a-second status line no longer waits for all drawing to finish.

## Other games (23 Dec)

Only what Midnight Club 3 uses had been built. Most games stopped at the start because of:
`sceCdSearchFile` (always "not found"), `sceCdDiskReady`, `sceCdInit`, disc streaming, the clock;
`LoadExecPS2`, `ExecPS2` and `SifLoadElf` (a small starter program that loads the game); kernel alarms and
the interrupt-safe `iEnableIntc` family; the console's own PADMAN; on the IOP: message boxes, memory
pools, heaps, alarms, vblank handlers, read callbacks. See `core/src/boot.cpp`, `iop_libs.cpp`; tests:
`tests/exectest.c`, `tests/iop/libs.c`.

Also fixed: after a timer 3 interrupt the interrupted code got `v0` back changed.
Still missing: CD audio, multitap, USB, network, and whatever each game shows in its log as
"not implemented", "not emulated yet" or "nothing provides".

## Games with their own controller driver, and three more stops (24 Dec)

From logs of five games that stopped at a still picture or said no controller was connected:

- **Kingdom Hearts, Shadow of the Colossus, Dragon Ball Z Budokai Tenkaichi 3** load Sony's other
  controller driver (dbcman, sio2d, ds2u / ds1o). It runs for real and talks to the controller packet by
  packet through sio2man, which nothing provided. `core/src/sio2.cpp` is the port with a DualShock 2 in
  port 1; `libSio2man` in `iop_libs.cpp` is the library (1.x and 2.x numbering); the chip's registers and
  its two DMA channels work too. Checked with the real PADMAN on top, with the built-in and with a real
  SIO2MAN: same results. An empty port fails on its own (bit 16 + n of the status), not the whole transfer.
- **Shadow of the Colossus** also asks for a file's details (getstat): now answered, with folders,
  64-bit seeks and console output.
- **Crash Twinsanity** keeps its stack in the scratchpad, so the file service has to put results there.
- **Ratchet & Clank: Up Your Arsenal** takes one big piece of IOP memory (service 0x80000003, functions
  4 and 5) for all its drivers; it got 0 and wrote over the start of memory. The module list
  (modload #16 to #18) is there as well.
- IOP disc commands take a moment now (0.2 ms and 0.07 ms a sector) and the "done" callback comes after
  that, never while interrupts are off. It used to be able to arrive before the driver had noted that it
  was reading, after which a streaming driver waits forever. A suspect for Vice City's freeze (no log yet).
- A stopped game's report now ends with the last calls to the IOP and their answers.

## The disc drive (24 Dec)

One model of the drive for both processors (`DriveTiming` in `disc.h`), checked with the ps2sdk's own
libcdvd on the EE side and `tests/iop/libs.c` on the IOP side:

- Reads, seeks and the rest take time and are answered in order (`System::cdCommandSeconds`, `finishCdJobs`):
  quick by default (0.3 ms, 0.03 ms a sector), or at the console's speed (Settings, "Original disc speed").
  Until then the drive says it is reading, `sceCdSync` is busy, and a second read has to wait.
- Reading past the end gives the console's read error; `sceCdBreak` ends a command as aborted; read
  progress, table of contents, tray state.
- CDs: 2328 and 2340 byte sectors with their headers, and CD audio from a raw image.
- The second "is the drive ready" service (0x8000059C) said no. Vice City and Ratchet use it.
- What Sony's streaming driver (CDVDSTM.IRX, on Vice City's and Dragon Ball's discs) needs from the
  drive library: `sceCdSC`, `sceCdRE`, `sceCdNop`, its own callbacks and the event flag.

Also: the memory card commands of early libraries (0x70 to 0x80), multitap services, IOP servers that
fetch their own requests (`sceSifGetNextRequest` / `ExecRequest`), calls from module to module, and
`Enable/DisableIntcHandler` and `...DmacHandler`.

## Vice City's freeze, and recordings from the phone (24 Dec)

From a log with six boots:

- **Vice City** stops right after its movies, in the start-up of its sound driver (SAMPMAN2, service
  0x65686579, function 0xA0000). The driver plays a steady tone and reads core 1's left output back from
  sound RAM (bytes 0x3000 to 0x303F) until it finds the tone there. The sound chip records its own output
  into the first 8 KB words of its RAM (voices 1 and 3, the dry and wet mix of both cores, core 0's
  output); ours did not. It does now, and an IRQ address inside one of these rings works as a clock.
- **Crash Twinsanity** and **Shadow of the Colossus** get further than before (the scratchpad results and
  getstat do their job) and then wait for something the log doesn't show: both were closed before the first
  report. Reports now come after 4, 15 and 60 seconds, and when a stopped game is left.
- Settings, "Record games that don't run": the disc parts a game reads are kept (`Disc::startRecording`),
  with the small files and the first 512 KB of the big ones (`scoutDisc`), 112 MB at most in parts of 28,
  and packed as ZIP files. `ps2run` boots such a recording, so the stop can be looked into here.
- The top of a log names the commit the app was built from.

## Checked against a real console (ps2autotests)

`tools/autotest.cpp` runs the prebuilt programs of the public ps2autotests suite and prints what the
program prints; the suite's `.expected` files hold a real PS2's output. 24 of 78 matched at first, 71 now.

What was wrong, and could stop a game: ReferThreadStatus gave the id instead of the state; only the first of
several handlers for one interrupt ran; MOV.S, ABS.S, NEG.S and friends changed the bits of numbers they only
carry; UNPACK V2/V3 left the missing fields alone; IOP threads, pools and interrupt calls gave other results
than Sony's; the fast VU engine kept running an old program when the EE wrote the new one itself.

Still different: the last bit of some FPU products and roots, FPU O/U flags, a branch in a branch's delay slot,
two attribute bits of IOP CreateThread, odd vpool sizes, the last bit of some EFU results.

Added next to that: DMA stall control (D_STADR), and in the sound chip silent voices that keep running (drivers use
them as clocks), volume sweeps, noise, pitch modulation, the mixer's switches and input volumes, reverb.
The built-in libsd (games without their own LIBSD.IRX) doesn't fill in the reverb presets yet.

Later: the VIF's codes are read on the EE's side first (`vifFeed`), so MARK, STAT and interrupts come in step
with the program, and the VIF stands still after an interrupt until FBRST.STC. VU pairs wait for registers that
aren't there yet (`vu_uses.h`); the divider, EFU and flags go on meanwhile, in both VU engines. The two engines
were compared on 500,000 random programs (VU_VERIFY) without a difference.

Homebrew that runs: wLaunchELF, Open PS2 Loader 1.1 and 1.2 (own disc, pad, sound and hard disk drivers), the demos in
PSI-Rockin/ps2demos. They showed two faults: a flip to a picture drawn earlier was never shown (still
screens stayed black), and reading GS_CSR in a loop cost a thread hand-over each time.

## Budokai Tenkaichi 3, and mods (27 Dec)

A log of a fight: 30 pictures a second to begin with, the GPU busy for 80-130 % of the time, 2.5 W for the
processor although the emulator's own clocks added up to a fraction of a core.

- **The thread nobody looked at.** With `PS2_WORKERS=1` the desktop runner uses the same threads as the phone.
  The one that prepares drawing (`renderLoop`) turned out to be the busiest of all: textures sent anew for each
  picture were decoded pixel by pixel. They go row by row from tables now (`decodeRect`): -65 % on that thread.
  The log's status line lists every thread's share of a core ("threads drawing 41 ee 23 ..."), and "fast cores"
  is about the last second only.
- **Strips.** The game copies its screen in strips 32 pixels wide, from one buffer to the one right behind it in
  memory. The margin added to the texels a strip reads reached into that next buffer, so each strip had to wait
  for the one before it: 16 jobs for the GPU, each with a copy of the pages. `texRegion` now works out exactly the
  texels a sprite reads. Alpha written where a 24-bit depth is read is no conflict either (`layoutHazard`, `apart`).
- **Blur steps** (a few sprites up to 256x256 that read what was just drawn) go to the compute kernel in one
  encoder instead of a render pass each. Render passes from menu to fight: 68,824 -> 32,001.
- **Small palettes** (8x2 pixels) go into VRAM on the GPU's side, a quarter of a block at a time; each used to
  stop the CPU until the GPU was done. **Palette textures** are sent as bytes instead of words.
- **Page hashes** (is this texture the one from before?) 64 bytes at a step.

Checked with `tools/gpu_emu` (raster, defer and shuffle on): Tenkaichi 3 from start to fight, five Midnight Club 3
recordings, Crash and Colossus: 232 pictures, none different.

Mods: `mods.cpp` applies xdelta (VCDIFF with lzma, djw or no second compression), PPF and IPS patches to a copy of
the player's own disc, and runs .pnach codes at every vblank. Mods that come as whole discs need nothing.

## Save states (27 Dec)

**Save states** (`savestate.cpp`, `snap.h`): every part of the machine lists what it keeps in `snapshot()`, one list for
both directions. A state is taken between two frames, with the drawing threads and the GPU finished. Left out:
whatever is worked out again (translated code, textures), notes for the log, settings, and the memory cards; a card
that has changed since counts as newly put in. Calls under way between the EE and the IOP's modules were functions
of the emulator and are plain data now, so that they can be kept; what still can't be (a module that is starting)
passes within a few frames (`snapshotReady`). About 43 MB, 2-15 MB in the file (LZ4 blocks with a checksum each).
Something new goes at the end and raises `kSnapshotVersion`; it is only read when it is there, so older states still load.

To check a change: `ps2run DISC --save-state FRAME:FILE`, `--load-state FILE`, `--reload-every N`. With
`PS2_VU_THREAD=0` a game carried on in a new process has the same state, to the last byte, as one that was never
interrupted (Tenkaichi 3 in its opening film, at the menus and in a fight; Crash; Colossus, but for the time of
day). With the phone's threads and GPU, saved and loaded every 137 frames: 71 pictures, none different.

**Deadline hint**: gone again (28 Dec). A work interval (`os_workgroup`) told iOS when each picture was due, and only
real-time threads may take part in one, so the EE, VU1, GS and drawing threads became that. A real-time thread that is
busy for long without a pause is taken for a runaway: the kernel put it at priority 4 on the efficiency cores and left
it there. In the user's log every game whose EE or VU1 thread was busy more than about 95 % fell to a quarter of its speed
that way (Crash 100 % to 27 %, Ratchet to 20 %, Colossus' cutscenes to 30 %: "priority 4" or "fast cores 17 %"), and
stayed there after the hint was switched off. No log from before it has a single such second. Fixed priorities
(`promoteThread`) don't have that problem.

## A controller in the menu (29 Dec)

- `MenuPad` turns a controller into a few keys. `ContentView` gets every press first (alerts, sheets) and passes the rest
  on to `menu`; whoever is on the screen `take`s it. A game never sees a press that was made in the menu.
- The room without its controller is a patch (`Out*.jpg`, `EmptyStand`) with layers of its own, so that themes paint it
  like the rest. Its edges run into the old layers, and it reaches up into the TV's glass, where the controller is
  reflected. `TubeLight*Out.jpg` is the TV's light without the controller in its way.
- The sounds come out of `tools/sounds/make.py`; nothing is sampled.

## Channels, shelves, keepsakes and settings for each game (29 Dec)

- **Going on another day**: leaving a game (menu, another app, lock button) writes the save state "Where I left off"
  (`keepMoment`). For the background it happens inside `didEnterBackground`, the last moment Metal may be used.
  States go one after the other through `stateQueue`; `waitForStates()` comes before the console is touched again.
  Starting over moves it to "Before starting over" instead of throwing it away. Off: Settings, "Keep my place in games".
- **TV channels**: the last 12 games played (`recent`); left/right or a swipe, with some snow and "CH n".
- **Shelves**: favorites and named ones are further boards of the cabinet (`rows`); empty ones are left out.
- **From outside**: held app icon (`offerShortcuts`), and "Continue last game" for the Action button, Siri and Shortcuts.
  Both only set `Wishes.next`; the menu grants it when it is there.
- **Disc animation**: full the first time a game is played, then the last bit of it (`DiscMotion`).
- **Keepsakes**: `Keep*.webp`, 8 x 4 pictures each: 24 going round, 8 losing heart. Which one a save has follows from its
  file name unless the player chose one. `KeepStills.webp` has all of them small, for the list.
- **Settings for one game**: `GameSettings` holds only what differs; `PlaySettings.general.with(own)` is what is used.

## The console's outside: controllers, cards, discs (29 Dec, later)

- **Motors** (`padMotors`): libpad's "set actuators" (0x07, with the assignment from 0x08) and bytes 3 to 8 of a poll on
  the wire. `Rumble.swift` hands them to the controller, or to the iPhone for one without motors.
- **Second port** (`pad2State`, `pad2Connected`), and how hard buttons are pressed (`padPressure`; triggers tell).
- **European picture**: SetGsCrt mode 3 makes a field last 1/50 s for the EE, the IOP and the app's clock. Such games ran
  a fifth too fast before.
- **Cards** (`cardfiles.cpp`): names (icon.sys, Shift-JIS), 3D icons (drawn in software, checked against the icon of a real
  game), .psu, whole cards of 8 MB and up. An icon's frame is { shape, keys, then for each key its time and value }: texts
  about the format count one key less and a longer head. `CardBackups.swift` copies a card before a game when it has changed.
- **Door of the drive** (`DiscTray`, `System::changeDisc`): open 1.5 s, looking 0.6 s, then ready; both libraries tell
  the game. Save states (version 3) know the label of the disc they were made with.
- **Where the player is**: the rich presence of an achievement set, for the TV and the history.
- **Pause screen** (`PauseView`): `pausing` keeps the game halted while sheets come and go over it.

## Threads that ask again and again (29 Dec)

`pollskip.cpp`. While Colossus waits, one of its threads goes round a loop of 82 instructions (lock, look, unlock, count
down) some 11,000 times a picture, a third of the EE's time. A round that is proven to change nothing but counters isn't
run any more: the time up to the next event passes at once, and the counters get what they would have. The proof is one or
two rounds in the interpreter with every word it touches written down; before each slice left out, all of that is compared
again. Counters may only be moved, added to and compared, all by the same step; the comparisons give the number of rounds
that are certain to be the same. Every 64th slice runs, so that interrupts don't always find the loop in the same place.

200 pictures of Colossus: kernel calls 6.5 million before, 1.3 million now; EE thread 2.06 s before, 1.34 s now; graphics
memory the same to the bit. Nothing in Crash (it has no such loop), and nothing lost either. `poll_unit` runs loops put
together at random with and without it and wants the same registers and memory at the end. "asking=" in a report says how
much of the time it was.

`Bus::hostPointer` counts as a write to what it points at (translated code there is thrown away). To look only, `lookAt`.

## Pictures drawn from themselves (29 Dec)

A shape textured with what the shapes before it have drawn has to wait for them: the run ends, pages are copied, a new
one begins. Three games did that for every shape of their shadows or colours. Each cost an iPhone 16's GPU about 25
microseconds: Hulk's 500 a field took 12 to 14 of the 16.7 ms there are (log of 28 Dec).

| Scene (15 fields) | runs before | now |
|---|---|---|
| Ratchet: Up Your Arsenal (SCUS-97353) | about 17,500 | 284 |
| Hulk: Ultimate Destruction (SLUS-20941) | 8,318 | 286 |
| Jak and Daxter (SCUS-97124) | about 5,800 | 722 |

- **Every pixel its own texel** (`GS::ownPixels`, `kGsTexSelf`): shadows are counted in the alpha of the picture, each side
  of a shadow's volume multiplying what is there. The kernel holds that value already; no memory is read at all.
- **Other bytes of the same words** (`vramTexHazard`): Hulk makes green from red and blue through an 8-bit texture. Reads
  and writes are now told apart byte by byte.

Graphics memory comes out the same to the bit, on the CPU and with the kernel run in `gpu_emu` (both ways of drawing).
`own_unit` compares hundreds of such shapes at once with one after the other; `own_unit gpu` (from `gpu_emu/build.sh`) counts runs.

**Save states run without their disc** as long as the game doesn't read from it: boot any other disc and load the state
(`System::loadSnapshot` itself doesn't ask which game it is). That is how these three were looked at.

## Code beside data (29 Dec)

A write to a page with translated code threw away everything translated from that page. Jak's engine keeps data beside
code: 2,500 translations and 960 dropped blocks a picture. `Bus::codeWords` has a bit for every translated word; only a write
to one of those counts. Nothing is dropped there now, and the EE thread has a sixth less to do.

Loops that wait for the vblank and make INTC_STAT's address anew in every round (`lui; lw`, Jak) are recognised too, and
the last 640 cycles of a slice aren't looped through any more: 65,656 reads of the register a picture before, 110 now.

Main thread for 120 fields, nothing drawn (this computer, evening of 28 Dec -> now): Jak 1.79 -> 1.24 s, Hulk 0.35 -> 0.22,
Colossus 0.93 -> 0.71, Ratchet 1.65 -> 1.46 (VU0's exact adder, `addExact`, works out one mask for both numbers instead of
one each; same result for 240 million pairs), Crash 1.08 -> 0.96.

A game that goes astray (seen with an incomplete disc) piled up calls until the memory was gone. It is stopped now.
Vibration: seen working in a Tenkaichi fight, both motors, the big one with changing strength.

## Hulk's squares, Ratchet's pause menu (29 Dec, evening)

- **FRAME's mask speaks of 32 bits**, also for a 16-bit buffer: of each part of the colour the upper bits count
  (`setupPixel` turns it into the pixel's own bits). It was laid over the pixel as it is. Hulk makes its glow in a 160x112
  copy and replaces its upper byte with 0x3FFF there: six bits of old textures stayed, and lit up as squares of 32 pixels.
  Crash's shadow was missing for the same reason. `mask_unit`.
- **The console's own IOP modules are in the module list** (`kResidents`), a module from memory is called "LBbyEE", and new
  stacks are all ones (`fillStack`). Ratchet & Clank: Up Your Arsenal's first driver counts the modules that begin with
  "cdvd", shifts a number by that and learns from it whether it may take 563 KB for packed menus. It never did, and Start
  stopped the game (TEQ at 0x4341B8: what it unpacks doesn't begin with "WAD"). **A state saved before this still has
  no menus in it**: such a game has to be started again from its memory card.
- **An answer from the IOP waits until the last one has been copied** (`sif0Ready_`, SifSetDChain). It used to be enough
  that the interrupt had been acknowledged. Seldom (once in 300 pictures with very short slices) one was written over the
  other, and whoever waited for it did so for ever. Most likely why Hulk stood still in the middle of a mission.
- "Fast processor engine", "Separate graphics thread" and "Work ahead" are on again whenever the app opens: one had been
  left off by accident, and every game ran at half its speed.

A state can play on without its disc if the disc in the drive claims to be big enough (`Disc::sectors_`): missing
sectors read as the end of a film.

## Shared faults from the user's game reports (28 Dec)

- **Mipmaps** (`GS::mipLevel`): the smaller copies of a texture were never used, so games that stream textures in small
  copies first (Hulk, Ratchet) showed whatever lay in memory where the large one goes. `mip_unit`.
- **Q in packed ST** waits for the next packed RGBAQ, and is 1 at each GIFtag. Jak's shadows.
- **Frame skip** left out parts of buffers that a game makes from the main picture (Colossus' light): brightness jumped.
  Such a buffer is now left out as a whole or not at all.
- **Memory card on the wire** (`rawcard.cpp`): Colossus brings its own card driver, which talks to the card through SIO2
  and never asks `MemoryCards`. It gets an 8 MB card of its own, `.card.ps2` in the card's folder. Checked through its
  driver (finds, reads, erases, writes); not with a save made in the game.
- **VU0 programs** go through the same translator as VU1's (`vu0_fast.cpp`); VU1 programs that end in a jump too (Hulk).
- **Macro instructions that keep flags** have handlers. Their first version turned denormal results into zero, which only
  `ee_block_unit` noticed (10 of 200000 cases; no recording did). It now checks each such instruction by itself, with flags.

Two runs of Colossus differ in a few bytes of memory: the time of day. Hold the clock still before comparing.

Open: Vice City (SLUS-20552) stops after its films (IOP calls 0x65686579, 0x65686578, black picture); Hulk's films, with
"Original disc speed" on, have not been measured without it.

## Achievements (27 Dec)

`achievements.cpp` wraps rcheevos' rc_client: signing in, the running game's set (looked at once a frame, only on the
emulator's thread), unlocks, and lists of games that aren't running (`achievementsets` and `unlocks`, so that looking
doesn't count as playing). The app does the networking (`TrophyClient.mm`) and the screens (`TrophyStore.swift`,
`TrophyScreens.swift`). Unlocks the site doesn't have yet are in a file until it does. How far counting achievements are
is part of a save state (`System::alongside`). `achievements_unit` has a stand-in for the site.

Casual mode only: hardcore would mean no save states and no codes, and RetroAchievements approves an emulator for it
only after six months in public. Their server sees "IS2/VERSION (iOS X.Y) rcheevos/12.5"; the version may only go up.

## Less heat (30 Dec)

Where it comes from, in the logs so far: the processor takes 1.0 to 2.7 W, 65 to 80 % of its time on the two big cores;
the graphics chip is busy 35 to 90 % of the time, the picture filter 3 to 10 % of it. Nothing is known yet from a
phone with this version. What was changed, the pictures being the same:

- **Fewer jobs for the graphics chip.** Two mistakes made it wait for nothing. Rows were counted that a shape doesn't
  have (one above, one or two below): copying a screen in strips then seemed to run into the buffer behind it. And a
  24-bit depth buffer was taken to write whole words, though the upper byte is left alone; Jak keeps its letters there, and
  every letter was a job. Now `enqueuePrim` counts exactly the pixels of a triangle or sprite, and `vramTexHazard`
  compares rectangles when pages meet. Jobs for 120 fields, threads as on the phone:

  | | before | now |
  |---|---|---|
  | Jak and Daxter | 9,625 | 3,522 |
  | Crash Twinsanity | 4,234 | 2,419 |
  | Hulk: Ultimate Destruction | 721 | 421 |
  | Ratchet: Up Your Arsenal | 3,274 | 2,703 |
  | Shadow of the Colossus | 4,082 | 3,946 |

- **Shapes without a pixel go nowhere** (`GS::seen`). 5 to 18 % of all triangles are so small that they miss every pixel.
- **Textures and shapes lie in memory the GPU reads itself** (`gpu_memory.h`). They were copied twice for every job that
  used them: 1 to 17 MB of textures and 2 to 11 MB of shapes a field. A texture is copied once now, when it is new
  (`TexEntry::serial`). The drawing thread needs a third less time for Ratchet, all threads together an eighth less.
- **Pixels aren't fetched if nothing looks at them** (`RasterPart::want`): a tenth to a third of what went into tile memory.
- **The GPU starts seldom** (`calm`): with time to spare the drawing thread waits up to 2 ms for more before it sends
  it off, instead of whenever the GPU is idle. A start wakes it up, and a pass cut in two is stored and fetched again. If
  anybody waits for the drawing it goes at once; if a vblank is late by 4 ms, the old way for 5 s.
- **Small cores** (`easing.h`, `easeThreads`): threads that need less than 28 % of a big core go to the small ones, first
  drawing and GS, then VU1, then the EE. Priority 20 is what iOS counts as "utility" (`sched_convert_pri_to_bucket` in
  its published source); a fixed priority can be changed back at any time, which a QoS class can't. Less than 1.5 ms left
  of a vblank, or pictures no longer even: everything back at once, the next try after 30 s, then 60, 120... The energy
  meter of the phone decides whether a step was worth it (8 s before against 8 s after).

In the log: "small cores N" (0 to 3), "gpu starts" a second, and "[app] small cores: drawing, VU1 (N W before, N W
after)". Settings, "Use less power when possible", turns the last two off.

Checked: 120 fields of five games with the threads of the phone, old and new, CPU and `gpu_emu` (jobs held back,
groups in random order, small rings): graphics memory the same to the bit. `easing_unit` runs the controller on a
made-up phone: light, busy, spiky, and one that saves nothing.

**A freeze found on the way.** The Mac that builds the app stood still for five hours in `own_unit`. The helpers that share
the processor's drawing (`WorkPool`) could take a piece of the next job when they came late to the last one; the
piece was lost and everybody waited. It is much older than this version. Pieces now carry the number of their job.
`pool_unit` got stuck within seconds before, and runs 400,000 jobs now; the workflow runs `own_unit` with helpers too, and
gives up on the tests after 20 minutes.
