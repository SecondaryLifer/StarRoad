# 2026-05-11 EOD — state, root cause, next steps

End of a marathon session. We went from `m1c` (first opcode batch) to a runnable `.3dsx` whose press-A executes 50M ticks of real transpiled boot code on Azahar. Then hit a hard wall and diagnosed it.

## What works end-to-end

- **Transpiler** parses 96.3% of the entire 13,313-routine disassembly cleanly.
- **Bulk emit** produces a single 35 MB / 785K LOC `smrpg_generated.c` reachable from the reset vector.
- **3DS app builds and runs.** `make` produces working `SuperMarioRPG.3dsx` + `SuperMarioRPG.cia`. Tested on Azahar — splash + party panel render, KEY_A triggers the transpiled boot, splash updates with live diagnostics afterward.
- **Memory bus** with IO trap dispatcher for `$2100-$21FF`, `$2200-$22FF`, `$4200-$43FF` ranges. PPU/SA-1/CPU IO writes route to handlers; non-IO addresses backed by a 16 MB flat byte buffer.
- **Runtime stubs** for VRAM ($2115-$2119 with 64 KB byte buffer), CGRAM ($2121/$2122 with 512-byte palette), general-purpose DMA ($4300-$437F + $420B trigger).
- **Boot fuse** via setjmp/longjmp + `smrpg_fuse_tick()` injected at every transpiled function entry and every taken branch. Aborts cleanly after N ticks so we never freeze the app on a runaway loop.
- **Splash HUD** shows live frame counter, boot count, fuse state, fn-entry count, IO ops, DMA transfers, last DMA destination, the 24-bit pointer at DP $20-$22, and the top-3 most-read DP byte addresses.
- **Rendering pipeline** verified working: 16×16 CGRAM swatch (BGR555→RGBA) + 32×32 VRAM heatmap. KEY_SELECT injects a synthetic rainbow palette + VRAM gradient to test the pipeline; renders correctly.

22 milestones tagged this session (m1d → m2d + assorted -fix / -fuse / -toggle / -stack / -20m / -pre tags).

## What the boot actually does on Azahar today

Press KEY_A on the splash, wait ~5-15 seconds, observe:

- ~5 fn entries early: SEI/CLD/CLC/XCE in `CODE_C07F90`, then the chain into `CODE_C00088`, which writes 12 real IO operations:
  - `$2100 [PPU]` × 65,537 (initial force-blank, then a 64KB garbage DMA — see below)
  - `$2200/$2201/$2202 [SA1]` SA-1 IRQ control / enable setup
  - `$2229/$2231 [SA1]` IRAM write-protection + Character Conversion DMA params
  - `$4200/$420C [CPU]` NMI + HDMA disable
- 1 DMA fired with channel 0's default-zero registers → 64KB sourced from `$00:0000` written to `$2100`. Almost certainly a side effect of an uninitialized-registers DMA self-test or a stale write; not meant to be a real graphics upload.
- ~50 million ticks of pure-CPU compute with **zero new IO writes** and **zero DMA**. Boot is in a tight loop dereferencing a 24-bit pointer stored at DP `$20:$21:$22`.

## Root cause of the stuck loop

The pointer at DP $20:$21:$22 reads as `$000020` — **it points to itself.** The boot meant to set up that pointer with the address of a ROM data table (decompressor source pointer, most likely) using:

```asm
LDA #DATA_SomeTable
STA $20
LDA #DATA_SomeTable>>8
STA $21
LDA #DATA_SomeTable>>16
STA $22
```

But back in **M1h** we made `#DATA_*` / `#CODE_*` / `#LABEL` immediate-label operands resolve to a **placeholder value of 0** because we never implemented address-resolution from the disassembly. So the boot's pointer-setup writes all-zeros, the pointer never gets a real ROM address, and the decompressor's inner loop reads garbage forever (50M iterations × 3 byte-reads per iter = the 150M+ DP reads visible in the diagnostic).

This is the single fundamental gap that's currently crippling every routine that uses pointer-based data access.

## Next milestone (M1o): label-address resolver

What it does: replace `#DATA_xxxx`/`#CODE_xxxx`/`#LABEL` operand=0 placeholders with the actual numeric address each label resolves to in the assembled ROM.

What it requires:

1. **Parse `org` directives across the entire disassembly.** The Yoshifanatic1 disassembly uses asar syntax; routine bodies live inside `org $XXXXXX` blocks, often nested inside the per-bank macros (`%SMRPGBankC0Macros` etc.). Need to walk the macro expansions to compute each label's final 24-bit address.
2. **Build a global symbol→address table.** Once we have all `LABEL: at $XXXXXX` mappings, store them alongside the existing `_get_symbols()` table.
3. **Resolve immediate-label operands at transpile time.** In `_try_parse_imm_label`, instead of returning `Instruction(opcode, AddrMode.IMM, 0)`, look up the label in the table and return its real address. For `>>16`/`<<8`/`+offset` arithmetic already handled by `_substitute_operand_expressions`, the label resolves to a numeric value first.
4. **Handle the LoROM/HiROM/SA-1 mapping translations.** SMRPG is a SA-1 cart with a hybrid mapping; labels in `$C0-$FF` banks need correct translation if the boot accesses them via `$00-$3F` mirrors or vice versa.

Expected effort: substantial — maybe a session-and-a-half. The disassembly's macro layout is the hard part; the table lookup is trivial once you have it.

## After M1o: load ROM into runtime bus

Even with correct pointer addresses, the boot will be dereferencing into the ROM range and finding our zero-initialized bus->ram. So:

- **Makefile:** copy `user/smrpg.sfc` to `romfs/smrpg.sfc` at build time (verify SHA-256 first).
- **`source/main.c`:** after `gfxInitDefault()`, mount romfs via `romfsInit()`, `fopen("romfs:/smrpg.sfc")`, read 4 MB into the bus's flat ram buffer at the right HiROM/SA-1 mapping addresses ($C0:0000-$FF:FFFF plus mirrors).

After both M1o and the ROM load: boot's decompressor reads real ROM data via real pointers → terminates correctly → uploads tiles to VRAM → palette to CGRAM → enters main loop → frames render. We'd then see real game graphics in the existing CGRAM swatch + VRAM heatmap visualizations, and the M2e tile renderer can land naturally on top.

## How to resume next session

Tell Claude: **`continue the SMRPG port`**. The auto-memory contains the full milestone history through `m2e-pre` plus the EOD findings (memory file `project_smrpg_3ds_port.md` ends with this exact diagnosis). Claude will see this doc via the docs/ tree. The first thing it should do is brainstorm-then-plan the M1o label-resolver, dispatch the resolver implementation, then push into ROM loading.

Optional more specific kickoff: **`continue the SMRPG port — start on M1o, the label-address resolver, per docs/superpowers/notes/2026-05-11-eod-state-and-next-steps.md`**.

Either works. Memory will provide enough context that the next session can pick up cleanly.
