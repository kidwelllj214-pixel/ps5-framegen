# Compatibility report

## 1. Firmware 14.42

| Item | Status | Evidence |
|---|---|---|
| SDK kernel profile for 14.42 (`0x14420000`) | Present in SDK master `crt/kernel.c` (cases `0x14000000` … `0x14420000`) | Source verified in repository |
| Build recipe | v0.50 SDK zip (SHA-256 `2993a69e…`) + `crt` from commit `dfcd88c5b30c6a…` (SHA-256 `f7c0c8f2…`) | Same recipe used by ViceTuner's Dockerfile |
| Payload binary | Built as x86_64 PS5 ELF with the SDK toolchain | GitHub Actions build |
| Runtime on 14.42 | **Verified on hardware** (jailbroken 14.42 console, payload sent through PS5Upload → elfldr on port 9021) | v0.1.1 `probe` and `demo` payloads ran: kernel reported `fw=0x14420001` against SDK profile `0x14420000`; kernel R/W, `kernel_dynlib_*` lookups and VideoOut all worked |
| Requires | Jailbreak with ELF loader (port 9021) and, for `probe`, kernel R/W args passed by the loader (ps5-payload-dev `elfldr` style) | v0.1.1 `probe` log on user console |
| Exact firmware checks in our code | None: no hard-coded firmware offsets; only the SDK's firmware profile table is used | Source review |
| v0.2.0 `probe` scan changes | Fault-tolerant readable-VMA scan with config; builds in CI, **not yet run on hardware** | Pending a console run |

What can break at runtime:

- If the ELF loader does not pass `rwpair/rwpipe/kpipe_addr`, kernel helpers fail. `selftest` does not need them; `probe` logs "kernel R/W unavailable" and finds no processes/pointers.
- If a future firmware differs from the SDK profile, `kernel_get_proc` / dynlib lookup fails; report the log line and it can be adapted.
- `demo` needs VideoOut/direct-memory permissions in the payload context. On the user's 14.42 console the 2-buffer direct-memory request was refused (`AllocateMainDirectMemory ... rc=0x80020023`, EAGAIN) and the v0.1.1 single-buffer fallback succeeded with `direct=9043968 bytes (slot=9043968, buffers=1)`.

## 2. GTA VI 01.003.001

Your copy: **official digital PS Store purchase** (`PPSA01547`), retail licence, firmware 14.42.

### Observed on your console (v0.1.1 `probe`, read-only, game running)

- Process: pid 485, title `PPSA01547`, comm `eboot.bin` — found by the GTA VI title-ID list.
- `eboot.bin` `.text` VMA: `prot=0x4` (execute-only, no read permission), `read_rc=0`, first 16 bytes read as zeros → **XOM confirmed** on this firmware/version.
- `libSceVideoOut` and `libSceGnmDriver` are loaded in the game process; `sceVideoOutSubmitFlip`, `sceVideoOutSubmitEopFlip`, `sceGnmSubmitCommandBuffers` and `sceGnmSubmitAndFlipCommandBuffers` resolved to non-zero addresses; `libSceAgc` is also present.
- VMMAP: 1047 VMAs, 347 writable. The first 512 MiB of writable memory was scanned (budget cap reached); **0** pointers to the four functions were found there.

Because the scan stopped at its 512 MiB RW cap, v0.2.0 replaces it with a two-pass readable-VMA scan: small VMAs (default ≤32 MiB, where GOT/data segments live) first, then larger ones, covering read-only VMAs as well, with a 2 GiB default budget (`probe.cfg` can raise it to 12 GiB) and logging of scanned/skipped bytes, copy failures and timing. Execute-only VMAs remain unreadable and are skipped.

| Question | Answer in this release (v0.2.0) |
|---|---|
| Can the payload generate frames *inside GTA VI* today? | **No.** No hook/attach is implemented. |
| Does the probe modify the game? | No — read-only sysctls and `mdbg_copyout`. |
| What does the probe determine? | GTA VI process(es) and title ID, eboot `.text` VMA protection and whether reads return zeros (XOM), `libSceVideoOut`/`libSceGnmDriver` bases and target symbol addresses plus the VMA protection/bytes of those code addresses, `libSceAgc` presence, and readable-VMA pointers (GOT candidates) to `sceVideoOutSubmitFlip`, `sceVideoOutSubmitEopFlip`, `sceGnmSubmitCommandBuffers`, `sceGnmSubmitAndFlipCommandBuffers`, with scan coverage stats. |
| What does a GOT hit mean? | A pointer to one of those functions exists in readable (possibly read-only) process memory — a candidate data-only hook slot. It does **not** mean a working hook exists yet, and a read-only slot still needs its page protection changed to patch. |
| What does zero hits mean? | The pointer may be resolved indirectly (e.g. a local PLT stub), stored in execute-only memory, or outside the configured scan budget; the v0.2.0 log reports `scanned_bytes` vs `readable_bytes` and `budget_exhausted`. |
| Does `demo` work with GTA VI? | It is standalone: close GTA VI first, then run `demo`; it does not overlay the game. |
| `demo` on hardware (v0.1.1) | Log confirms 1200 frames presented in 20 s at 1080p (600 real + 600 generated, 0 holds, 60.0 fps reported) using the single-buffer fallback. The demo image was not visibly confirmed on the TV while the PS5 home screen stayed visible, so visual override of the system UI is unverified. |
| Does `selftest` work with GTA VI? | Independent of the game; **not yet run on hardware**. |
| Title IDs checked | `PPSA01547`, `PPSA38500`, `PPSA29660` |
| Game-version-specific offsets used | None |

### What would make in-game frame generation possible

1. Probe finds a hookable slot (writable pointer, or a readable/relocatable GOT entry) for a flip function.
2. Inject a small runtime into the game's address space that replaces the SubmitFlip import and submits one extra generated flip per real flip.
3. Generate the in-between frame on the GPU from the game's back buffer (or CPU from correctly synchronised buffers) — needs buffer addresses/format, which are game/AGC-specific.
4. Validate frame pacing, HUD ghosting and latency against 01.003.001.

None of steps 2–4 are claimed here.

## 3. Feature × setup matrix

| Feature | 14.42 jailbroken | Digital PS Store GTA VI 01.003.001 | Verified by |
|---|---|---|---|
| `make host-test` | N/A (host) | N/A | CI run |
| Build `framegen*.elf` | Requires SDK build | — | CI run |
| `selftest` | Expected to run | Independent of game | Not hardware-tested |
| `probe` v0.1.1 | Ran (kernel R/W, dynlib, XOM check, 512 MiB RW scan) | Read-only on running game | Hardware-tested on user console |
| `probe` v0.2.0 | Builds in CI | Read-only; wider readable-VMA scan | Pending hardware run |
| `demo` v0.1.1 | Ran; 1200 flips in 20 s, 60 fps logged; visual output over VSH unconfirmed | Standalone only (game closed) | Hardware-run on user console (log) |
| In-game frame generation | — | **Not implemented** | — |

## 4. Honest statement

This repository is a genuine PS5 frame-generation research project: it contains a tested CPU interpolation engine, a real VideoOut presentation path with the PS5 tiled framebuffer layout, a scheduler, and a read-only GTA VI probe that has now been run on a jailbroken 14.42 console against the retail digital GTA VI 01.003.001. It does **not** yet deliver in-game generated frames for GTA VI, and it does not claim to. The v0.2.0 probe widens the memory scan to find the data-only hook surface needed for the next step.
