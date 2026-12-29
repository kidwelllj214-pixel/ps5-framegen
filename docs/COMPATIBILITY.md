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
| v0.2.0 `probe` wider scan | **Ran on hardware**: 4048 readable VMAs / 2 GiB in ~7.5 s, 2 hook pointers found in read-only memory | v0.2.0 log on user console |
| v0.3.0 `probe` hit details / exec census / RO-write self-test | **Ran on hardware**: hits identified (1× `sceVideoOutSubmitFlip`, 1× `sceGnmSubmitAndFlipCommandBuffers`, read-only `prot=0x1`); 13 writable+executable VMAs exist; plain `mdbg_copyin` did not modify a read-only page | v0.3.0 log on user console |
| v0.4.0 `probe` write test + summary file | **Ran on hardware**: `mdbg_copyin` blocked on both RW and RO test pages (`wr_rc=1`); `kernel_mprotect` returned 0 (`mp_before=0x1`) but the write still relies on a working primitive — `kernel_proc_copyin` has a page-table + direct-map fallback | v0.4.0 summary on user console |
| v0.5.0 `hook` mode (data-only GOT trampoline + call counter) | Builds in CI, **not yet run on hardware** | Pending a console run |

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

### Observed on your console (v0.2.0 `probe`, read-only, GTA VI running)

- Process: pid 505, title `PPSA01547`, comm `eboot.bin`; `eboot.bin` `.text` again `prot=0x4`, reads zeros → XOM.
- All four resolved flip-function code VMAs (`sceVideoOutSubmitFlip`, `sceVideoOutSubmitEopFlip`, `sceGnmSubmitCommandBuffers`, `sceGnmSubmitAndFlipCommandBuffers`) are execute-only (`prot=0x4`) too — system module code is also XOM.
- VMMAP: 1013 VMAs, 350 RW. Scan: 4048 readable VMAs scanned, 2 GiB budget reached in ~7.5 s, `copy_fail=0`, skipped ~3.55 GiB (budget exhausted).
- **Result: `data-only hook surface PRESENT (2 pointer(s) in readable memory)`** — two 8-byte pointers to the tracked flip functions exist in readable memory, in read-only VMAs (`prot=0x1`). Because the pages are read-only, patching them requires a write that bypasses page protection or changing the protection first — v0.3.0 probes this (`mdbg_copyin` self-test on a read-only page) and dumps the exact hit slot/neighbours and executable VMA options.

The v0.2.0 scan (replacing the v0.1.1 512 MiB RW cap) is a two-pass readable-VMA scan: small VMAs (default ≤32 MiB, where GOT/data segments live) first, then larger ones, covering read-only VMAs as well, with a 2 GiB default budget (`probe.cfg` can raise it to 12 GiB) and logging of scanned/skipped bytes, copy failures and timing. Execute-only VMAs remain unreadable and are skipped. v0.3.0 adds exact hit details (slot, VMA, neighbouring qwords), executable-VMA census (wx/rx/xo), module-base VMA logging, and a self-test of whether `mdbg_copyin` can write a read-only page.

### Observed on your console (v0.3.0 `probe`, read-only, GTA VI running)

- `mdbg_copyin` self-test on a read-only page: `rc=0` but the value stayed unchanged → plain debug write does not modify a read-only page (it likely needs the VMA protection changed first).
- All four flip-function code VMAs and the `libSceVideoOut`/`libSceGnmDriver`/`libSceAgc` base VMAs are execute-only (`prot=0x4`, reads return zeros).
- Memory map: 13 writable+executable VMAs (`prot=0x7`, WX) exist in the GTA VI process — candidates for hosting hook code — alongside read+exec and execute-only VMAs.
- Targets: `sceVideoOutSubmitFlip` **1 hit**, `sceVideoOutSubmitEopFlip` 0 hits, `sceGnmSubmitCommandBuffers` 0 hits, `sceGnmSubmitAndFlipCommandBuffers` **1 hit**.
- Both hit slots are in read-only memory (`prot=0x1`, no path): `hit[0]` is the `sceVideoOutSubmitFlip` pointer and `hit[1]` the `sceGnmSubmitAndFlipCommandBuffers` pointer. Neighbouring qwords were dumped in the log.
- v0.4.0 therefore tests the remaining write path: `kernel_mprotect(pid, page, size, RW)` → `mdbg_copyin` → restore `RO`, and writes a compact `/data/ps5-framegen/summary.txt` with just the key values.

### Observed on your console (v0.4.0 `summary.txt`)

- `ro_write rw=blocked ro=blocked mprotect=blocked mp_before=0x1 mp_rc=0 wr_rc=1 restore_rc=0`: `mdbg_copyin` did not modify even a plain writable test page (returned 1), so the write primitive for the hook must be `kernel_proc_copyin` (SDK implementation tries `mdbg_copyin` first, then walks the target page tables and writes through `KERNEL_ADDRESS_DMAP_BASE` with `kernel_copyin`).
- v0.5.0 adds mode `hook`: self-tests `kernel_proc_copyin` on own RW and RO pages (aborts before touching the game if either fails), resolves `sceGnmSubmitAndFlipCommandBuffers`, finds its GOT slot with the same scan, finds a 128-byte zero run in a WX VMA, writes a 30-byte trampoline that atomically increments a call counter then jumps to the original function, patches the read-only GOT slot with `kernel_proc_copyin`, logs the counter for 15 s (`hook.cfg` `seconds=1..120`), and restores the slot and the original code bytes. Output: `/data/ps5-framegen/hook.txt` + `framegen.log`.

| Question | Answer in this release (v0.5.0) |
|---|---|
| Can the payload generate frames *inside GTA VI* today? | **No.** No hook/attach is implemented. |
| Does the probe modify the game? | No — read-only sysctls and `mdbg_copyout`. |
| What does the probe determine? | GTA VI process(es) and title ID, eboot `.text` VMA protection and whether reads return zeros (XOM), `libSceVideoOut`/`libSceGnmDriver`/`libSceAgc` bases, target symbol addresses with their code VMA protection/bytes, readable-VMA pointers (GOT candidates) to `sceVideoOutSubmitFlip`, `sceVideoOutSubmitEopFlip`, `sceGnmSubmitCommandBuffers`, `sceGnmSubmitAndFlipCommandBuffers` with scan coverage stats, and (v0.3.0) each hit's slot, VMA, neighbouring qwords, the writable+executable VMA list, and an `mdbg_copyin` read-only-page write self-test. |
| What does a GOT hit mean? | A pointer to one of those functions exists in readable (possibly read-only) process memory — a candidate data-only hook slot. It does **not** mean a working hook exists yet, and a read-only slot still needs its page protection changed (or a protection-bypassing write) to patch. |
| What does zero hits mean? | The pointer may be resolved indirectly (e.g. a local PLT stub), stored in execute-only memory, or outside the configured scan budget; the v0.2.0 log reports `scanned_bytes` vs `readable_bytes` and `budget_exhausted`. On your console v0.2.0 found 2 hits. |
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
| `probe` v0.2.0 | Ran (readable scan, 2 GiB, 2 hook pointers in RO memory found) | Read-only on running 01.003.001 | Hardware-tested on user console |
| `probe` v0.3.0 | Ran (hits identified, WX VMAs found, mdbg RO write blocked) | Read-only on running 01.003.001 | Hardware-tested on user console |
| `probe` v0.4.0 | Ran (mdbg blocked, mprotect rc=0, summary.txt written) | Read-only on running 01.003.001 | Hardware-tested on user console |
| `hook` v0.5.0 | Builds in CI | Temporarily patches Gnm flip GOT slot, counts calls, restores | Pending hardware run |
| `demo` v0.1.1 | Ran; 1200 flips in 20 s, 60 fps logged; visual output over VSH unconfirmed | Standalone only (game closed) | Hardware-run on user console (log) |
| In-game frame generation | — | **Not implemented** | — |

## 4. Honest statement

This repository is a genuine PS5 frame-generation research project: it contains a tested CPU interpolation engine, a real VideoOut presentation path with the PS5 tiled framebuffer layout, a scheduler, and a read-only GTA VI probe run on a jailbroken 14.42 console against the retail digital GTA VI 01.003.001. The probe identified 2 pointers to the flip functions in read-only memory (`sceVideoOutSubmitFlip`, `sceGnmSubmitAndFlipCommandBuffers`) and 13 writable+executable VMAs; v0.5.0 adds the first live data-only hook mode that redirects the Gnm flip GOT slot through a trampoline in WX memory, counts calls, and restores everything. It still generates **no in-game frames** and does not claim to.
