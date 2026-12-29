# ps5-framegen

A research prototype for **screen-space frame generation on PlayStation 5 homebrew**, targeting a jailbroken PS5 on firmware 14.42 and investigating (read-only) the retail digital copy of **GTA VI 01.003.001**.

Repository: <https://github.com/kidwelllj214-pixel/ps5-framegen>

**Download:** every successful `main` build is published on the [Releases page](https://github.com/kidwelllj214-pixel/ps5-framegen/releases) as the rolling **nightly** prerelease, with three ready-to-send payloads:
- [`framegen.elf`](https://github.com/kidwelllj214-pixel/ps5-framegen/releases/download/nightly/framegen.elf) — default mode `selftest`
- [`framegen-demo.elf`](https://github.com/kidwelllj214-pixel/ps5-framegen/releases/download/nightly/framegen-demo.elf) — default mode `demo` (standalone 30→60 demo; close GTA VI first)
- [`framegen-probe.elf`](https://github.com/kidwelllj214-pixel/ps5-framegen/releases/download/nightly/framegen-probe.elf) — default mode `probe` (read-only GTA VI inspection; run with GTA VI open)
- [`framegen-hook.elf`](https://github.com/kidwelllj214-pixel/ps5-framegen/releases/download/nightly/framegen-hook.elf) — default mode `hook` (GTA VI running; installs a temporary data-only GOT hook for 15 s, counts calls, restores)

Release notes list each file's SHA-256. Tagged `v*` builds create normal releases. Action artifacts stay available under Actions.

> **Status:** research prototype (`v0.5.0`). The CPU interpolation engine, scheduler, tiled VideoOut presenter, diagnostic selftest and read-only GTA VI probe are implemented. On a jailbroken 14.42 console, the probe found **2 pointers to the flip functions in read-only memory** (`sceVideoOutSubmitFlip`, `sceGnmSubmitAndFlipCommandBuffers`) and 13 writable+executable VMAs in the game process. v0.5.0 adds the first live hook mode: it resolves the `sceGnmSubmitAndFlipCommandBuffers` GOT slot at runtime, writes a 30-byte trampoline into a WX VMA using `kernel_proc_copyin`, redirects the slot to it, counts game calls for 15 s, then restores both. **It does not generate in-game frames yet** — this verifies the hook path end to end. Read `docs/COMPATIBILITY.md` before expecting in-game results.

## What is implemented

| Part | State | Notes |
|---|---|---|
| `src/core/framegen.c` — blend and block-matching motion-compensated interpolation | Implemented, host-tested in CI | Pure CPU, works on plain pixel buffers |
| `src/core/pacing.c` — source/display scheduler | Implemented, host-tested | Real / generated / hold decisions + alpha |
| `src/core/tilemap.c` — PS5 VideoOut tiled framebuffer layout | Implemented, host-tested | Layout derived from the PS5 SDL driver |
| `src/core/perf.c`, `scene.c` | Implemented | Timing stats, deterministic benchmark/demo scenes |
| `src/ps5/videoout.c` — standalone VideoOut presenter | Implemented; hardware-run in `demo` | Opens its own 1080p output (single-buffer fallback when the 2-buffer request is refused); does not touch a game. Visual output while VSH home screen is active is unconfirmed |
| `src/ps5/main.c` modes `selftest`, `demo` | `demo` implemented and hardware-run; `selftest` not hardware-tested | `demo` = 30 fps source → 60 fps output with generated frames (log: 1200 flips / 20 s, 600 generated, 60.0 fps) |
| `src/ps5/sysprobe.c` mode `probe` | Implemented; v0.3.0 hardware-tested (hook slots identified, WX VMAs found), v0.4.0 write test showed `mdbg_copyin` blocked | Read-only: process/title ID, XOM check, symbol resolution, readable-VMA pointer scan, hit slot/VMA/neighbour dump, exec-VMA census, write self-test, compact `summary.txt` |
| `src/ps5/sysprobe.c` mode `hook` | Implemented, builds in CI, **not yet run on hardware** | Fleetingly patches the `sceGnmSubmitAndFlipCommandBuffers` GOT slot to a 30-byte counter trampoline in a WX VMA, logs call counts, restores slot and code |
| Live in-game attach/hook for GTA VI | **Not implemented** | Requires a data-only hook and injected runtime; see `docs/COMPATIBILITY.md` |
| GPU (RDNA2) compute interpolation shader | **Not implemented** | The engine is CPU-only in this version |

## Build and run

### Host tests (no console needed)

```sh
make host-test
```

Builds `build/test_framegen` and runs correctness tests plus CPU benchmarks for 1280×720 and 1920×1080.

### PS5 payload

Requirements: Linux with `clang-18`, `lld-18`, `llvm-18-dev`, `make`, `wget`, `unzip`. The SDK script pins the exact recipe used by current 14.42 payloads: **ps5-payload-sdk v0.50** plus the **crt object from commit `dfcd88c`** (firmware 14.42 kernel offsets).

```sh
sh scripts/build_sdk.sh                 # installs SDK to $HOME/ps5-payload-sdk
export PS5_PAYLOAD_SDK=$HOME/ps5-payload-sdk
make                                    # builds framegen.elf
make send PS5_HOST=<ps5-ip>            # sends to elfldr on port 9021
```

The GitHub Actions workflow runs the host tests, builds the SDK, compiles `framegen.elf`, uploads it as an artifact, and publishes it to a GitHub Release for `v*` tags.

### Payload modes

Choose a mode by writing it to `/data/ps5-framegen/mode` (one word), or pass it as `argv[1]` when your loader supports arguments. Default is `selftest`.

| Mode | What it does | Requirements |
|---|---|---|
| `selftest` | Runs blend/motion benchmarks at 720p and 1080p and a synthetic quality test; logs on-device timings | Any jailbroken PS5 + ELF loader |
| `probe` | Enumerates `eboot.bin` processes, finds GTA VI title IDs (`PPSA01547`, `PPSA38500`, `PPSA29660`), checks eboot `.text` permissions/XOM read, resolves `libSceVideoOut` symbols (`sceVideoOutSubmitFlip`, `sceVideoOutSubmitEopFlip`) and `libSceGnmDriver` symbols (`sceGnmSubmitCommandBuffers`, `sceGnmSubmitAndFlipCommandBuffers`), scans RW VMAs for pointers to them. **Read-only.** | Kernel R/W passed by the ELF loader (e.g. ps5-payload-dev `elfldr`), GTA VI running |
| `demo` | Standalone 1080p60 VideoOut demo: renders a 30 fps source and presents 60 fps using generated frames. Does not attach to GTA VI. | VideoOut access; close the game first. Optional `/data/ps5-framegen/demo.cfg` (`mode=blend|motion`, `seconds=1..300`) |

Logs go to `/data/ps5-framegen/framegen.log`, `/dev/klog` (prefix `[framegen]`), and a PS5 notification is sent at start and finish.

See [`docs/TESTING.md`](docs/TESTING.md) for deployment, log fields and troubleshooting.

### Measured results (host CI, 2026-12-29, Ubuntu 24.04 runner CPU)

These are from the actual GitHub Actions `host-tests` run, not estimates:

- Synthetic moving-square test: blend MSE **128.835** (PSNR **27.03 dB**, ghosted) vs motion-compensated MSE **0.000** (PSNR **99.00 dB**), 6/60 blocks moving.
- 1280×720: blend **2.42 ms/frame**, motion **4.18 ms/frame**.
- 1920×1080: blend **5.40 ms/frame**, motion **9.75 ms/frame**.

Host CPU ≠ PS5 Zen 2 CPU; the payload's `selftest` prints the corresponding on-device numbers. All other checks pass, including scheduler simulations: 30→60 (60 real + 60 generated per 2 s), 40→60 (80 real + 40 generated per 2 s) and 60→120 (120 real + 120 generated per 2 s) with zero holds, plus tilemap bijection and buffer fit.

### Measured on hardware (jailbroken 14.42 console, GTA VI `PPSA01547` / 01.003.001)

- `probe` v0.1.1 found GTA VI pid 485 (`PPSA01547`), confirmed eboot `.text` is execute-only (`prot=0x4`, read bytes zeros), resolved `libSceVideoOut` and `libSceGnmDriver` flip functions, and found `GOT_hits=0` in 512 MiB of scanned writable memory (1047 VMAs, 347 RW).
- `probe` v0.2.0 (pid 505, `PPSA01547`) scanned 4048 readable VMAs / 2 GiB in ~7.5 s (budget exhausted; ~3.55 GiB skipped, copy_fail=0) and found **2 pointers** to the tracked flip functions in read-only memory (`prot=0x1`) → `data-only hook surface PRESENT`. The code VMAs of all four system functions are execute-only (`prot=0x4`) as well.
- `probe` v0.3.0 identified the two hits: 1× `sceVideoOutSubmitFlip` + 1× `sceGnmSubmitAndFlipCommandBuffers`, both slots in read-only memory (`prot=0x1`). It found 13 writable+executable VMAs (`prot=0x7`) in the game process, and its self-test showed `mdbg_copyin` returns 0 but does not change a read-only page.
- `probe` v0.4.0 summary showed `mdbg_copyin` failed on our test pages (`rw=blocked ro=blocked`, `wr_rc=1`) while `kernel_mprotect` itself returned 0 (`mp_before=0x1`); the working primitive is `kernel_proc_copyin`, which falls back to a page-table walk + kernel direct-map write.
- `demo` v0.1.1 log: 1200 frames in 20.01 s, 600 real + 600 generated, 0 holds, out_fps 60.0, using the 9,043,968-byte single-buffer VideoOut fallback. The visual image was not observed over the PS5 home screen.

Details and caveats: [`docs/COMPATIBILITY.md`](docs/COMPATIBILITY.md).

## Compatibility summary

- **Firmware 14.42:** payload is built with the SDK `crt` that contains the `0x14420000` (14.42) kernel profile. **Runtime verified on hardware:** `probe` and `demo` ran on a jailbroken 14.42 console (kernel reported `fw=0x14420001`).
- **GTA VI 01.003.001 (retail PS Store digital):** no in-game frame generation is claimed yet. On the user's console the read-only probe found the game as `PPSA01547`, confirmed XOM (`prot=0x4`, reads return zeros), resolved the VideoOut/Gnm flip symbols, identified 2 pointers to them in read-only memory, and found 13 writable+executable VMAs. v0.5.0 adds a temporary data-only hook test (count trampoline on the Gnm flip GOT slot, auto-restored). Full analysis: [`docs/COMPATIBILITY.md`](docs/COMPATIBILITY.md).
- **Technical background and algorithm choices:** [`docs/RESEARCH.md`](docs/RESEARCH.md).

## Repository layout

```
src/core/    portable C: framegen, pacing, perf, scene, tilemap
src/ps5/     PS5 payload: main, log, sysprobe, videoout
tests/       host tests + benchmarks
scripts/     build_sdk.sh (SDK v0.50 + dfcd88c crt)
docs/        RESEARCH.md, COMPATIBILITY.md, TESTING.md
.github/workflows/build.yml
```

## Credits and licences

- Project code: GPL-3.0-or-later (see `LICENSE`).
- Built with [ps5-payload-sdk](https://github.com/ps5-payload-dev/sdk) (GPL-3.0-or-later) and loaded by [elfldr](https://github.com/ps5-payload-dev/elfldr).
- PS5 VideoOut opening sequence and tiled framebuffer layout follow the [ps5-payload-dev/SDL](https://github.com/ps5-payload-dev/SDL) PS5 video driver (zlib licence, © 2026 John Törnblom).
- The probe uses SDK kernel/dynlib primitives (`kernel_dynlib_*`, `mdbg_copyout`, `sysctl KERN_PROC_VMMAP`), the same public interfaces used by existing PS5 payloads.
