# Compatibility report

## 1. Firmware 14.42

| Item | Status | Evidence |
|---|---|---|
| SDK kernel profile for 14.42 (`0x14420000`) | Present in SDK master `crt/kernel.c` (cases `0x14000000` … `0x14420000`) | Source verified in repository |
| Build recipe | v0.50 SDK zip (SHA-256 `2993a69e…`) + `crt` from commit `dfcd88c5b30c6a…` (SHA-256 `f7c0c8f2…`) | Same recipe used by ViceTuner's Dockerfile |
| Payload binary compatibility | Built as x86_64 PS5 ELF with the SDK toolchain; CI compile only in this repo | GitHub Actions build |
| Runtime on 14.42 | **Not yet verified on hardware by the author** | — |
| Requires | Jailbreak with ELF loader (port 9021) and, for `probe`, kernel R/W args passed by the loader (ps5-payload-dev `elfldr` style) | SDK `crt/kernel.c` `__kernel_init` |
| Exact firmware checks in our code | None: no hard-coded firmware offsets; only the SDK's firmware profile table is used | Source review |

What can break at runtime:

- If the ELF loader does not pass `rwpair/rwpipe/kpipe_addr`, kernel helpers fail. `selftest` does not need them; `probe` logs "kernel R/W unavailable" and finds no processes/pointers.
- If 14.42's actual kernel differs from the SDK profile, `kernel_get_proc` / dynlib lookup fails; report the log line and we can adapt.
- `demo` needs VideoOut/direct-memory permissions in the payload context. The sequence is copied from SDL's payload driver; if `sceVideoOutOpen` or buffer registration is refused, the log reports the failing call and error code.

## 2. GTA VI 01.003.001

Your copy: **official digital PS Store purchase**, retail licence, firmware 14.42.

| Question | Answer in this release |
|---|---|
| Can the payload generate frames *inside GTA VI* today? | **No.** No hook/attach is implemented in v0.1.0. |
| Does the probe modify the game? | No — read-only sysctls and `mdbg_copyout`. |
| What does the probe determine? | GTA VI process(es) and title ID, eboot `.text` VMA protection and whether reads return zeros (XOM), `libSceVideoOut` base and addresses of `SubmitFlip`/`SubmitEopFlip`, `libSceGnmDriver` base and `sceGnmSubmitCommandBuffers`/`sceGnmSubmitAndFlipCommandBuffers`, presence of writable pointers (GOT candidates) to those functions, plus `libSceAgc` presence. |
| What does a GOT hit mean? | A writable data-only import pointer exists — the prerequisite for a retail-safe hook. It does **not** mean a working hook exists yet. |
| What does zero hits mean? | The pointer may be resolved indirectly (e.g. local PLT stub) or outside the 512 MiB scan budget; the probe log says how much was scanned. |
| Does `demo` work with GTA VI? | It is standalone: close GTA VI first, then run `demo`; it does not overlay the game. |
| Does `selftest` work with GTA VI? | Yes, independent of the game; can run while GTA VI is open. |
| Title IDs checked | `PPSA01547`, `PPSA38500`, `PPSA29660` |
| Game-version-specific offsets used | None |

### What would make in-game frame generation possible

1. Probe confirms the GOT candidate and the game build's XOM state.
2. Inject a small runtime into the game's address space (or map a shared executable page) that replaces the SubmitFlip import and submits one extra generated flip per real flip.
3. Generate the in-between frame on the GPU from the game's back buffer (or CPU from correctly synchronised buffers) — needs buffer addresses/format, which are game/AGC-specific.
4. Validate frame pacing, HUD ghosting and latency against 01.003.001.

None of steps 2–4 are claimed here.

## 3. Feature × setup matrix

| Feature | 14.42 jailbroken | Digital PS Store GTA VI 01.003.001 | Verified by |
|---|---|---|---|
| `make host-test` | N/A (host) | N/A | CI run |
| Build `framegen.elf` | Requires SDK build | — | CI run |
| `selftest` | Expected to run | Independent of game | Not hardware-tested |
| `probe` | Needs kernel R/W | Read-only on running game | Not hardware-tested |
| `demo` | Needs VideoOut access | Standalone only (game closed) | Not hardware-tested |
| In-game frame generation | — | **Not implemented** | — |

## 4. Honest statement

This repository is a genuine, buildable PS5 frame-generation research project: it contains a tested CPU interpolation engine, a real VideoOut presentation path with the correct PS5 tiled framebuffer layout, a scheduler, and a read-only GTA VI probe. It does **not** yet deliver in-game generated frames for a retail GTA VI copy, and it does not claim to. The probe exists precisely to establish, on your console, which data-only hook path remains open under firmware 14.42's XOM protection.
