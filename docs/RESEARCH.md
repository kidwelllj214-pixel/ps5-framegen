# Research notes — PS5 frame generation

This document records the technical research behind `ps5-framegen` as of the initial prototype (v0.1.0). It separates **platform facts**, **what existing PS5 projects do**, and **what this repository implements**.

## 1. Target platform facts

- **Console:** PS5 (Prospero), x86_64 Zen 2, RDNA2 GPU, 16 GB GDDR6. Firmware 14.x.
- **Homebrew model:** an ELF payload is loaded into a process by an ELF loader such as [ps5-payload-dev/elfldr](https://github.com/ps5-payload-dev/elfldr) (port 9021). The SDK `crt` receives kernel R/W primitives (`rwpair`, `rwpipe`, `kpipe_addr`, `kdata_base_addr`) from the loader and exposes them as `kernel_copyin/copyout`, `kernel_get_proc`, `kernel_dynlib_*`, `mdbg_copyin/out`.
- **Firmware 14.42 in the SDK:** `crt/kernel.c` in the SDK master contains a profile for `0x14420000` (14.42). The published v0.50 SDK zip only lists up to 14.22; therefore current 14.42 payloads combine v0.50 with the `crt` from commit `dfcd88c`. This project does the same in `scripts/build_sdk.sh` (hashes pinned).
- **Retail game code protection (XOM):** on firmware 14.x, PS Store copies map `eboot.bin` `.text` as execute-only. Code reads return zeros and code writes do not work through the debug syscall. Data segments remain readable/writable. This is why GTA VI frame-gen projects that check game bytes or patch code (ViceFX, FGNG, VPatch-style tools) fail on retail copies and work on decrypted/FPKG dumps.
- **Public title IDs for GTA VI:** `PPSA01547`, `PPSA38500`, `PPSA29660`.

## 2. What public PS5 frame-generation projects do

Public projects (ViceTuner, Kacper's ViceTuner, ViceFX, FGNG, LPZ, Amalgam, Prospero-SK-LSFG, Prism5, FloridaPerf) share a common architecture:

1. A payload attaches to the game process and identifies the game build (byte checks / offsets).
2. It hooks the render submission path (GPU command buffers / motion vectors / depth) or the flip path.
3. A GPU compute shader performs interpolation:
   - motion-vector + depth reprojection (game data), or
   - FSR 3.1 optical-flow frame generation, or
   - a port of Lossless Scaling's LSFG shaders (user-supplied DLL data).
4. Generated frames are scheduled at display rate with anti-lag and HUD masks.

Consequences:

- They need **read access to game code** for version checks and patching → blocked by XOM on retail 14.x copies.
- They need the game's **motion vectors and depth buffers** → requires hooking the game's own renderer, so they are game-version specific.
- Porting PC technologies is not automatic: NVIDIA DLSS-FG is unavailable on PS5; AMD FSR 4 Frame Generation is RDNA4-only; PS5 projects use FSR 3.1 FG (RDNA2-compatible) and FSR 4 upscaling.

## 3. Hook surfaces considered for this project

| Surface | What it offers | Constraints |
|---|---|---|
| Game `.text` hooking | Full control of a function | XOM on retail copies; needs write + executable injection and per-build offsets |
| Game GOT/import pointer (data) | Redirect a call to `sceVideoOutSubmitFlip` / GPU submit to a replacement | GOT is writable data, but the replacement must live inside the game's address space (injected code page, or a shared mapping) and the target game must import the symbol |
| Kernel-level video/flip path | Could add extra flips globally | Requires kernel code patching or service hooks; not attempted here |
| Screen-space pipeline on our own VideoOut | Real frames output on console, no game integration | Cannot see the game's buffers; only works when our payload owns the output |
| Screen-space pipeline on a captured game stream | Works with retail games | Requires a capture device/PC; off-console interpolation |

The retail-XOM-safe design is: **never depend on reading game `.text`; operate on pixels**. The missing piece for in-game use is obtaining the game's presented frames (or a shared pointer to them) plus writing into the game's display pipeline.

## 4. Architecture of this prototype

### 4.1 Interpolation core (`src/core/framegen.c`)

Inputs: `prev`, `cur`, `out` frames of 32-bit packed pixels (RGBA byte order), time `t` in (0,1).

- **Blend mode:** per-pixel channel-wise lerp without floats:
  `blend(a,b,w) = ((a*(256-w) + b*w + 128) >> 8)` per byte using two 16-bit-lane masked multiplies. Cost O(pixels), very low. No motion vectors → ghosting on fast movement.
- **Motion mode:**
  1. Downsample both frames to a 1/4-resolution luma grid (one sample per 4×4 pixels).
  2. Partition into blocks (default 32×32 full-res = 8×8 luma samples); exhaustive search ±`search_radius/4` quarter-res pixels (default ±2 → ±8 full-res px) minimizing SAD to the current frame's block.
  3. Accept motion when it improves SAD over static by more than `sad_threshold × block_area` (default 2 per sample).
  4. Propagate motion to flat/undetermined blocks when ≥2 of 4 neighbours agree.
  5. Warp toward the midpoint: for output pixel `p`, sample `prev` at `p - t·d` and `cur` at `p + (1-t)·d` (nearest-neighbour, clamped), then blend. Static blocks use plain blend.
  6. Stats: total blocks and blocks with motion.

Limitations: no depth/motion vectors; nearest-neighbour warping; block matching cannot represent rotation/zoom or occlusion; HUD regions are blended like everything else. The motion search is the dominant cost.

### 4.2 Pacing (`src/core/pacing.c`)

`fg_pacing_tick(now, source_ready)` returns:

- `REAL` when a new source frame is ready (updates last-source timestamp),
- `GENERATED` with `alpha = elapsed / source_interval` clamped to [0.02, 0.98],
- `HOLD` when the source is more than 1.5 intervals late (avoids rubber-banding).

For 30→60, display ticks alternate REAL and GENERATED with alpha ≈ 0.5.

### 4.3 VideoOut demo (`src/ps5/videoout.c`, `src/core/tilemap.c`)

- Opens `sceVideoOutOpen(0xff, 0, 0, NULL)`, allocates 64 MiB main direct memory, maps it and registers two 32 MiB buffers with `sceVideoOutSetBufferAttribute2(..., 1920, 1080, ...)` + `sceVideoOutRegisterBuffers2`.
- PS5 scanout reads a **tiled** layout (512×128 tiles, 8-row bands, XOR swizzle). `tilemap.c` implements the mapping derived from the PS5 SDL driver and the host tests verify it is a bijection matching the index formula for a 128×32 frame; 1080p needs 8,912,896 bytes per buffer, well within the 32 MiB slot.
- Each present step: tile-blit linear frame → direct-memory slot, `sceVideoOutSubmitFlip(handle, slot, 1, arg)`, wait on the flip event queue.
- This proves a frame-generation pipeline **on real PS5 output hardware**, but only for frames our payload renders itself.

### 4.4 Read-only GTA VI probe (`src/ps5/sysprobe.c`)

For a running GTA VI process:

1. `sysctl(KERN_PROC_PROC)` lists processes; `sceKernelGetAppInfo` + title-ID pattern scan identifies `PPSA01547/38500/29660`.
2. `sysctl(KERN_PROC_VMMAP, pid)` enumerates VMAs; logs `eboot.bin` `.text` protection, attempts a 16-byte `mdbg_copyout` at `base+0x1000` and reports whether it reads zeros (XOM evidence).
3. `kernel_dynlib_handle(pid, "libSceVideoOut.sprx")` → `kernel_dynlib_mapbase_addr` and `kernel_dynlib_dlsym` for `sceVideoOutSubmitFlip` and `sceVideoOutSubmitEopFlip`; `libSceGnmDriver.sprx` → `sceGnmSubmitCommandBuffers` and `sceGnmSubmitAndFlipCommandBuffers`; also logs `libSceAgc` base if present.
4. Scans readable+writable VMAs (up to 512 MiB) for 8-byte values equal to any resolved target address; logs up to 24 hits as GOT candidates and per-target hit counts.

Nothing is written to the game. A hit would prove a writable import slot exists; installing a hook still requires injecting a replacement routine into the game's address space (separate step, not implemented).

## 4.5 Measured host results (CI, 2026-12-29)

GitHub Actions run on Ubuntu 24.04 runner CPU (`make host-test`):

- Synthetic motion pair (320×180): blend MSE 128.835 → PSNR 27.03 dB; motion MSE 0.000 → PSNR 99.00 dB; 6/60 blocks with motion.
- 1280×720: blend 2.42 ms, motion 4.18 ms per generated frame.
- 1920×1080: blend 5.40 ms, motion 9.75 ms per generated frame.
- Pacing simulation: 60 display ticks at 60 Hz with 30 fps sources → 30 REAL + 30 GENERATED, alpha ≈ 0.5, zero holds; late source (>1.5 intervals) → HOLD.
- Extended scheduler simulations over 2 s, all with zero holds: 30→60 = 60 real + 60 generated; 40→60 = 80 real + 40 generated; 60→120 = 120 real + 120 generated. (The demo mode itself renders 30 fps → 60 Hz; 40→60 and 60→120 are scheduler-feasible and cost-bound by the per-frame engine time above.)
- Tilemap: blit matches index formula and is collision-free on a 128×32 frame; 1080p tiled buffer is 8,912,896 bytes ≤ 32 MiB slot.

## 5. Performance targets and feasibility

| Target | Mechanism | CPU prototype feasibility | Notes |
|---|---|---|---|
| 30 → 60 | 1 generated frame per source interval, alpha 0.5 | Yes if per-frame cost ≤ 33 ms budget for the generated frame | Host CI numbers printed by tests; PS5 numbers from `selftest` |
| 40 → 60 | Generated frames at alpha 1/3, 2/3 (2 per 3 source frames) or alternating single generated frames | Yes | Scheduler already supports arbitrary alpha; uneven cadence benefit from VRR |
| 60 → 120 | 1 generated frame per 16.7 ms | Blend likely yes; motion search unlikely on CPU at 1080p | Real GPU shader needed for this target |

Latency: generating an intermediate frame requires holding the newest real frame until display — adds up to one source interval unless paired with an anti-lag scheme. The demo does not compensate (no game input). Image quality: blend = ghosting proportional to motion; block-motion warp reduces ghosting for translational motion but fails on occlusion, rotation, HUD, and flat-texture blocks (propagation helps interiors). GPU headroom: the CPU path steals from the game's CPU budget; GPU compute on RDNA2 (Oberon gfx1013) is the right long-term home.

## 6. Why no in-game frame generation yet

1. Getting the game's frames or GPU resources requires attaching to a running retail game. Its `.text` is XOM, and current public tools read game code for offsets.
2. The safe data-only route needs (a) a writable pointer slot (the probe tests this), and (b) a way to execute our replacement code inside the game's address space and return to its display pipeline.
3. Even with a hook, our own buffer set cannot be flipped by our process while the game owns the VideoOut; the game's own flip path must be intercepted and extra flips submitted using its buffers — a kernel/AGC-level or in-process operation.
4. GTA VI 01.003.001-specific offsets/interfaces are unknown; the probe is the first concrete step to learn them on the target console.

## 7. References

- ps5-payload-sdk: <https://github.com/ps5-payload-dev/sdk> (README, `crt/kernel.c`, `include/ps5/kernel.h`, `include/ps5/mdbg.h`)
- elfldr: <https://github.com/ps5-payload-dev/elfldr>
- PS5 SDL video driver (VideoOut/tilemap): <https://github.com/ps5-payload-dev/SDL/tree/release-2.30.x-ps5/src/video/ps5>
- ViceTuner (14.42 build recipe, kernel R/W + page-table write technique, XOM notes): <https://github.com/HSgod/ViceTuner>
- ViceFX, FGNG, LPZ, Prism5 project pages (see prior frame-gen survey)
