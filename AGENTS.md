# AGENTS.md — RE: Code Veronica X (recvx) port + decomp

Read this first after every `/clear`. Companion: `CLAUDE.md` (identical rules), `TODO_RE.md` (live checklist; update it as work lands).

## Standing task rules (from the project author — do not drop)
1. **Gap audit first.** Scan `src/` (decomp, C) and `port/` (3DS/wasm host layer, C) for `TODO`, stubs, `INCLUDE_ASM`/inline-asm bodies, incomplete SCD/room-script opcodes, and missing enemy/item/camera/cutscene logic. Cross-reference the retail binary (`private/SLUS_201.84`, `config/asm`, disc contents via `port/tools/isols.py`; search strings/tables such as AFS, RDT, PLD, EM, SYS, ROOM and the main-loop / script jump tables). Keep the prioritized checklist in `TODO_RE.md`.
2. **Functional parity only.** Do NOT run `/permute` or chase byte-for-byte compiler matching. Write clean, readable C with 100% functional parity to the original logic. (Follow `decomp-code-rules` for naming/honesty — no fake code — but byte-exactness is not a goal and not a gate.)
3. **Protect platform code.** Keep working graphics (`port/render`, `port/ps2/gs.c`, `vu_strip.c`), audio (`snd_synth.c`, `adx_out.c`, `platform/3ds/audio_3ds.c`), input, and the file-system/disc abstraction (`port/ps2/io.c`, `disc.c`) intact unless a newly recovered game function must hook into them.
4. **Persist across `/clear`.** These rules live in `CLAUDE.md` and `AGENTS.md`. Work in small batches, tick items in `TODO_RE.md`, commit nothing unless the user asks.

## Layout
- `src/` — PS2 decomp (C, MWCC dialect). Shared by the port; do not reformat wholesale.
- `port/` — native port. `tools/hostify.py` rewrites decomp sources at build time; `ps2/` replaces PS2 hardware layers; `shim/` replaces the Sony SDK headers; `render/3ds`, `platform/3ds` are the 3DS host. See `port/PORT_NOTES.md`.
- `private/SLUS_201.84` (gitignored) is the retail ELF; `config/*.yaml|symbol_addrs.txt` hold the splat config/symbols.
- The port is **C**, not C++.

## Verified facts
- The decomp README states gameplay/engine/enemy AI are decompiled; remaining gaps are mostly hardware-facing replacements in `port/` and asm-only functions.
- Build (3DS): `cmake -S port -B build/port-3ds -G Ninja -DCMAKE_TOOLCHAIN_FILE=port/cmake/3ds-clang.cmake && ninja -C build/port-3ds recvx_sdcard`. Syntax census: `python3 port/tools/census.py`.
