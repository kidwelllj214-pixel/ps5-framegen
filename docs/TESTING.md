# Testing and installation guide

## 1. Get the ELF

- **Rolling nightly release (easiest):** [Releases](https://github.com/kidwelllj214-pixel/ps5-framegen/releases) → **Nightly build (main)**. Direct download links:
  - [`framegen.elf`](https://github.com/kidwelllj214-pixel/ps5-framegen/releases/download/nightly/framegen.elf) — starts in `selftest` (also honours `/data/ps5-framegen/mode`)
  - [`framegen-demo.elf`](https://github.com/kidwelllj214-pixel/ps5-framegen/releases/download/nightly/framegen-demo.elf) — starts directly in `demo` (standalone; close GTA VI first)
  - [`framegen-probe.elf`](https://github.com/kidwelllj214-pixel/ps5-framegen/releases/download/nightly/framegen-probe.elf) — starts directly in `probe` (run with GTA VI open)
  - [`framegen-hook.elf`](https://github.com/kidwelllj214-pixel/ps5-framegen/releases/download/nightly/framegen-hook.elf) — starts directly in `hook` (GTA VI running; temporary GOT hook test, auto-restores)
  Release notes include SHA-256 for each file.
- **GitHub Actions artifact:** latest run of the `build` workflow → download `framegen-elf-<sha>`; it contains all three ELFs.
- **Tagged release:** a `v*` tag publishes a normal GitHub Release with the three ELFs.
- **Build yourself:** see README (`scripts/build_sdk.sh`, `make MODE=selftest|demo|probe`).

Do not rename the ELF unless your loader cares; the payload does not depend on its filename.

## 2. Requirements on the console

- Jailbroken PS5 on firmware 14.42 with an ELF loader reachable on port 9021 (ps5-payload-dev `elfldr`, typically started by your payload manager / kstuff chain).
- For `probe`: kernel R/W must be active and passed to the payload (standard `elfldr` behaviour on a jailbroken console). `selftest` works without it.
- For `demo`: no game running; VideoOut must be free. The payload opens its own 1080p output.

## 3. Choose a mode

Default mode is `selftest`. To change it, create `/data/ps5-framegen/mode` containing a single word (`selftest`, `probe`, `demo` or `hook`). You can create the folder/file with FTP (`ftpsrv`) or your file manager. Some loaders also pass arguments; `argv[1]` overrides the file.

For `demo`, optionally create `/data/ps5-framegen/demo.cfg`:

```
mode=blend
seconds=20
```

`mode=motion` enables block-matching compensation (heavier, better on moving content). `seconds` is 1–300.

For `probe`, optionally create `/data/ps5-framegen/probe.cfg` to change the memory scan:

```
budget_mb=2048
small_vma_mb=32
scan_ro=1
```

`budget_mb` is the total bytes scanned (1–12288, default 2048). `small_vma_mb` sets the "small VMA" pass threshold (1–256, default 32): readable VMAs up to that size are scanned first, then the rest. `scan_ro=0` restricts the scan to writable VMAs only (default scans all readable VMAs, including read-only ones).

For `hook`, optionally create `/data/ps5-framegen/hook.cfg`:

```
seconds=15
```

`seconds` is how long the temporary hook stays installed (1–120, default 15). The hook is removed and the original GOT slot and code bytes are restored before the payload exits.

## 4. Send the payload

- With the SDK tool: `make send PS5_HOST=<console-ip>` (sends to port 9021).
- With your payload manager: choose `framegen.elf` and send it as a payload to port 9021.
- Do **not** load it on top of another payload that owns VideoOut for `demo`; `probe` can run while GTA VI is open. Close other performance payloads (ViceTuner, VI patches) while testing to avoid confounding.

## 5. Logs

- File: `/data/ps5-framegen/framegen.log` (fallback `/tmp/framegen.log` if `/data` is not writable).
- Kernel log: `/dev/klog` lines prefixed `[framegen]` (use `klogsrv` on port 3232 or your log viewer).
- A PS5 notification appears on start and completion.

Fetch the log with FTP or `cat /data/ps5-framegen/framegen.log` via a shell payload.

### `selftest` — what to look for

```
INFO ps5-framegen v0.5.0 starting (mode=selftest, ...)
INFO kernel args: fw=0x14420000
INFO selftest: blend  MSE=...
INFO selftest: motion MSE=... moving_blocks=.../...
INFO selftest: 1280x720 mode=blend avg=... ms/frame (on-device) ...
INFO selftest: 1280x720 mode=motion avg=... ms/frame (on-device) ...
INFO selftest: 1920x1080 mode=blend avg=... ms/frame (on-device) ...
INFO selftest: 1920x1080 mode=motion avg=... ms/frame (on-device) ...
```

This gives real PS5 CPU timings; the host CI numbers are not representative of console performance. For 30→60 at 1080p, generated-frame cost should stay under ~33 ms to keep up; blend should be far below that.

### `probe` — what to look for

Run while GTA VI is at the title screen or in-game, ideally in story mode:

```
INFO probe: read-only GTA VI inspection starting
INFO SDK firmware profile: 0x14420000 (14.42)
INFO probe: RO write test rw_page=works ro_page=blocked mprotect_write=works (mp_before=0x1 mp_rc=0 wr_rc=0 restore_rc=0)
INFO probe: eboot pid=... tid=PPSA01547 comm=eboot.bin
INFO probe: GTA VI candidate pid=... title=PPSA01547
INFO probe: eboot.bin handle=... mapbase=0x...
INFO probe: libSceVideoOut base=0x... SubmitFlip=0x... SubmitEopFlip=0x...
INFO probe: libSceAgc base=0x...
INFO probe: libSceGnmDriver base=0x... SubmitCommandBuffers=0x... SubmitAndFlip=0x...
INFO probe: eboot .text VMA [...] prot=0x4 read_rc=0 bytes=0000000000000000... (execute-only VMA)
INFO probe: VMAs total=... rw=... readable=... readable_bytes=...
INFO probe: exec VMAs wx=... wx_bytes=... rx=... rx_bytes=... xo=... xo_bytes=...
INFO probe: WX VMA [0x...] prot=0x... path=...
INFO probe: module libSceVideoOut base=0x... VMA [...] prot=0x... path=...
INFO probe: module libSceAgc base=0x... VMA [...] prot=0x... path=...
INFO probe: module libSceGnmDriver base=0x... VMA [...] prot=0x... path=...
INFO probe: code sceVideoOutSubmitFlip VMA [...] prot=0x... read_rc=... bytes=... (...)
INFO probe: code sceGnmSubmitCommandBuffers VMA [...] prot=0x... read_rc=... bytes=... (...)
INFO probe: scan cfg budget_mib=2048 small_vma_mib=32 scan_ro=1
INFO probe: GOT? pid=... prot=0x1 addr=0x... value=0x... (sceVideoOutSubmitFlip)
INFO probe: scan progress scanned_mib=512 vmas=... hits=... elapsed_ms=...
INFO probe: scan done vmas_scanned=... scanned_bytes=... skipped_vmas=... skipped_bytes=... copy_fail=... hits=... budget_bytes=... elapsed_ms=...
INFO probe: target sceVideoOutSubmitFlip addr=0x... hits=...
INFO probe: target sceGnmSubmitCommandBuffers addr=0x... hits=...
INFO probe: hit[0] target=... slot=0x... value=0x... vma=[0x...] prot=0x... path=...
INFO probe: hit[0] around=... ... [...] ... ...
INFO probe: data-only hook surface PRESENT (N pointer(s) in readable memory)
INFO probe: done, GTA VI processes=1
```
or
```
INFO probe: no import pointer found in scanned readable memory (scanned_bytes=... of readable_bytes=..., budget_exhausted=yes|no)
```
or `no GTA VI process ...`.

Interpretation:

- `prot=0x4` for the eboot `.text` VMA (no read bit) and `bytes=0000…` confirms XOM. Observed on the user's 14.42 console with GTA VI 01.003.001 (`PPSA01547`, pid 485).
- `SubmitFlip=0` (or `SubmitCommandBuffers=0`) means symbol resolution failed for that module (module not loaded in that process or lookup failed).
- `probe: code <name> VMA [...] prot=...` shows whether the resolved system function itself lives in readable or execute-only memory — useful for deciding where a hook can go.
- `probe: module <name> base=... VMA ...` shows the protection/path of the module's mapped base segment; `probe: exec VMAs wx/rx/xo` counts writable+executable, read+executable and execute-only VMAs (WX candidates for hosting hook code).
- `probe: RO write test ...` tests three write paths on our own page: `rw_page` (plain writable page via `mdbg_copyin`), `ro_page` (read-only page via `mdbg_copyin`) and `mprotect_write` (`kernel_mprotect` to RW → `mdbg_copyin` → restore RO). `works`/`blocked` per path tells us how the read-only GOT slot can be patched.
- v0.4.0 also writes `/data/ps5-framegen/summary.txt` — a short version of the key results (pid/tid, hit slots/values/VMAs, targets, scan stats, exec census, write test) that is easier to photograph than the full log.
- `GOT?` lines (up to 48 logged) list candidate addresses in readable memory with the VMA protection; v0.3.0 also logs each hit's `slot`, containing `vma`, `path`, and the two qwords on each side (`hit[i] around=...`).
- `scanned_bytes` vs `readable_bytes` and `budget_exhausted` tell you whether the scan covered all readable memory or stopped at the budget (`probe.cfg`).
- These are findings for the next development step, not an active hook.
- v0.1.1 on the user's console reported: 1047 VMAs, 347 RW, 512 MiB scanned (cap reached), `GOT_hits=0`.
- v0.2.0 on the user's console reported: 1013 VMAs, 350 RW, 4048 VMAs / 2 GiB scanned in ~7.5 s (budget exhausted, `copy_fail=0`), all four flip-function code VMAs execute-only (`prot=0x4`), **2 hits in read-only memory (`prot=0x1`)**, `data-only hook surface PRESENT`.
- v0.3.0 on the user's console reported: hits were 1× `sceVideoOutSubmitFlip` and 1× `sceGnmSubmitAndFlipCommandBuffers` (both `prot=0x1`); 13 writable+executable VMAs exist; plain `mdbg_copyin` reported rc=0 but did not modify a read-only page.
- If kernel R/W is unavailable, the log warns and no process details appear. In that case `selftest` still works.

### `hook` — temporary data-only hook test

Built as `framegen-hook.elf`. Run with GTA VI running. Expect:

```
INFO hook: GTA VI data-only hook test starting
INFO hook: kernel_proc_copyin self-test rw=works ro=works (rc_rw=0 rc_ro=0)
INFO hook: pid=... tid=PPSA01547
INFO hook: sceGnmSubmitAndFlipCommandBuffers=0x...
INFO hook: slot scan scanned_bytes=... hits=... elapsed_ms=...
INFO hook: slot=0x... value=0x... vma=[0x.....0x...] prot=0x1
INFO hook: code area=0x... in WX VMA [0x.....0x...]
INFO hook: code write rc=0 read_rc=0 verify=ok
INFO hook: slot patch rc=0 read_rc=0 readback=0x... (ok)
INFO hook: ACTIVE for 15 s (counter at 0x...); stay in game
INFO hook: calls=... elapsed=2.0s
...
INFO hook: active phase done calls=...
INFO hook: slot restore rc=0 read_rc=0 now=0x... (ok)
INFO hook: code restore rc=0
INFO hook: DONE (hook removed, game untouched now)
```

`hook.txt` in `/data/ps5-framegen/` has the same key results in a short form. If `calls` stays 0, the game did not call through that GOT slot (it uses another path); if the self-test says `blocked`, nothing in the game is touched.

### `demo` — verifying frames are actually generated

Expect:

```
INFO demo: 1920x1080 source=30 fps target=60 fps mode=blend seconds=20
INFO VideoOut opened: 1920x1080 handle=... direct=9043968 bytes (slot=9043968, buffers=1)
INFO demo: DONE frames=... real=... generated=... hold=... elapsed=... out_fps=... gen_avg=... ms ...
```

`buffers=1` means the single-buffer fallback was used (on the user's 14.42 console the 2-buffer request was refused with `rc=0x80020023`).

Checks that frame generation is operating:

1. Display: smooth moving blocks at a regular cadence (the scene is procedural; blocks move every source frame).
2. Counts: `generated` ≈ `real` and `out_fps` near 60 for 30 fps source (e.g. 20 s → ~600 real, ~600 generated, ~60 fps); `hold` should be 0 or near 0.
3. `gen_avg` reflects engine cost per generated frame; `present_avg` includes tile blit + flip wait.
4. Compare `mode=motion` vs `mode=blend` with the same `seconds`: motion should show fewer doubled edges on the moving blocks, at higher `gen_avg`.

If `out_fps` is far below 60 or `hold` dominates, the CPU/VideoOut cannot keep up at 1080p; try blend mode or shorter runs.

## 6. Troubleshooting

| Symptom | Likely cause | Action |
|---|---|---|
| Payload does not appear | ELF not sent to the loader / wrong port | Re-send to port 9021; check loader logs |
| Only `klog` shows the start line, file missing | `/data` not writable | Check `/tmp/framegen.log` |
| `probe` says "no GTA VI process" | Game not running or different title ID | Start GTA VI; check the logged `tid=` lines and report them |
| `probe` kernel R/W unavailable | Loader did not pass rwpair/rwpipe | Use a standard ps5-payload-dev elfldr-compatible loader on your 14.42 jailbreak |
| `demo` VideoOut open fails | VideoOut busy (game or another payload owns it) | Close the game and other VideoOut payloads; reboot if needed |
| `AllocateMainDirectMemory ... failed rc=0x80020023` | 0x80020023 is EAGAIN (direct-memory pool refused the request). v0.1.1 requests only what 1080p needs (18,087,936 bytes instead of 64 MiB) and falls back to a single 9,043,968-byte buffer if the 2-buffer request is refused | Use the latest build; send the new log if it still fails |
| `demo` runs but image is wrong/garbled | Tile layout or buffer slot mismatch | Note firmware/display settings and report; tilemap test passes on host, so this would be a hardware-layout issue to fix |
| Console crash/hang | Experimental payload; kernel access or VideoOut sequence risk | Reboot into jailbreak, reduce to `selftest`, restore from backup if needed — test on a spare profile/save backup |

## 7. Safety

- Back up your PS5 saves before running experimental payloads.
- `probe` performs no writes to GTA VI. `selftest` writes nothing outside the log. `demo` uses its own direct-memory buffers and closes VideoOut on exit.
- Do not run during a game update; do not combine with other frame-gen payloads.
