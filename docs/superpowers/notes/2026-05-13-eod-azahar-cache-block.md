# 2026-05-13 EOD — Engine progress M1o → M2, then blocked on Azahar cache

## TL;DR

Huge engine progress (14 milestones, M1o through M2). On-device validation
loop hit a wall: Azahar caches the previously-loaded `.3dsx` and we can't
reliably get fresh builds in front of the user without solving that. Next
session needs to start by fixing the deployment loop (most likely via
`.cia` install on Home Menu instead of "Load 3DSX").

## What landed this session (in order)

| Tag    | Commit  | What it does |
|--------|---------|--------------|
| M1o    | a47994c | Label address resolver from self-describing names (`DATA_FF024E` → `$FF024E`) |
| M1p    | da8ddde | Load `smrpg.sfc` into runtime bus via romfs (incl. `RomFs:` block in RSF) |
| M1q    | 96a8f9f | `JMP (addr,x)` lowered to real C switches; +3K routines reachable |
| M1r    | 371a6cd | 8-bit X/Y writes zero high byte (65c816 spec) — fixed M1q dispatch fall-through |
| M1s    | ccc3652 | Entry-width inference from `.w`/`.b` immediate suffixes |
| M1t    | ebff3a2 | Per-function call counter on splash; named the next hot routine |
| **M1u**| 7325701 | **INC/DEC handle memory modes** — previously decrementing A instead of memory. Hidden bug since M0; affected hundreds of inner loops |
| M1v    | 8170c50 | Default X-flag = 16-bit (most SMRPG code runs that way). First decompressor EOS:1 |
| M1v2/3 | 4461a9f / 62c2d8e | Splash diagnostics: IO vs Fn fuse, DMA totals, B-bus target, hottest CODE_ |
| M1v4   | bef4020 | DMA fuse exemption — let boot run past fade. Caused Azahar hard crash. Reverted |
| M1v5–7 | d725678 / 1f0d72b / e2594d9 | Diagnostic-only; M1v6 fixed `splash_draw` not rendering hint (M0 bug) |
| M1v9   | 5d86e45 | Reverted M1v4. Back to known-good state |
| M1w/x/y | c7b6a29 / 7e81cdc / 517a642 | Fuse bisection looking for crash trigger |
| M1z    | 910aa9a | **ARM exception handler** via `threadOnException`. Captures PC/FAR/FSR; longjmps out so Azahar survives any fault |
| M2     | dd7a97b | Re-added `$2100`-DMA fuse exemption under M1z's safety net. **First M1z run hit 50M IO with NO exceptions — earlier "A crashes" were Azahar state, not real faults** |

## Outstanding question — Azahar build caching

Build at `09:08` (UTC) produces a fresh `.3dsx` on disk. Azahar continues
showing `ROM OK build 07:03:02` (= older build's `__TIME__`) on the splash
hint even after:
- Multiple `make clean && make` cycles (verified `__TIME__` updates in
  generated strings via `strings SuperMarioRPG.3dsx`)
- `File → Load 3DSX` on the same path
- Fully quitting and reopening Azahar

The on-disk `.3dsx` md5 changes between rebuilds, but Azahar serves
something else. The user prefers `.cia` per `feedback_cia_output.md`;
suggested workflow for next session:
1. Try `Install CIA` from Azahar menu on the freshly built
   `SuperMarioRPG.cia`
2. Launch from Home Menu (uses Azahar's title storage, refreshed by each
   Install CIA)
3. If still cached, investigate Azahar's cache dirs (`~/.local/share/azahar-emu/`
   etc.) and clear between builds

## Current state of the .3dsx (M2 — `13:57` UTC = `15:57` local)

- Auto-trigger removed; only KEY_A starts the boot
- Persistent splash hint: `ROM OK build HH:MM:SS. Press A.`
- Status: `B:N IO/FN/EXC/OK Fn:NN hot=... C=... DMA:N/N->XX EOS:N`
  - If EXC fires: appends ` | EXC t=N PC=AAAAAAAA FAR=BBBBBBBB FSR=X`
- Sub: `kdown=XX held=XX seen=XX` (accumulated, captures every press)
- IO fuse = 50M; Fn fuse = 100M; `$2100`-DMA exempt from IO fuse
- libctru exception handler on `threadOnException` will catch the next
  real transpiler crash and surface it via the EXC suffix

## Next-session plan

1. **Get fresh builds into Azahar.** Try the `.cia` install path before
   anything else.
2. Once M2 is verified running (hint shows recent timestamp), press A and
   see what comes through.
3. **Most likely outcome:** either real game graphics start appearing in
   the CGRAM swatch / VRAM heatmap (huge milestone — we'd then design M3
   software-PPU rendering), OR an `EXC t=... PC=...` line names the
   transpilation bug for us to fix.
4. **Fallback:** if Azahar caching persists despite the `.cia` path,
   look at the cache locations directly.

## To resume

`continue the SMRPG port — start by fixing the Azahar build-caching
loop (try .cia install via Home Menu), then test M2 per
docs/superpowers/notes/2026-05-13-eod-azahar-cache-block.md`
