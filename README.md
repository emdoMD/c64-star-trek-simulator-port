# Star Trek: Strategic Operations Simulator — C64 → Linux ports

A reverse-engineering / learning project: the Commodore 64 cartridge game
**"Star Trek: Strategic Operations Simulator"** (Sega, 1983, programmed by
Joe Sengir) was disassembled and its game logic reimplemented as native Linux
terminal executables in C. There are two versions:

| Version | Files | What it is |
|---|---|---|
| **tui** | `star_trek-tui.c` → `star_trek-tui` | The original port: plain ASCII scanner, no sound |
| **gfx** | `star_trek-gfx.c` → `star_trek-gfx` | Enhanced: Unicode graphics, framed display, animations, **SID-style sound** |

Both implement the **same game rules** (reverse-engineered from the ROM); the
gfx version only upgrades the presentation.

```
ROM (16 KB 6502 cartridge image)
        │  disassembled + analysed
        ▼
game rules, data tables, state machine
        │  reimplemented in C
        ▼
star_trek-tui   (plain)      star_trek-gfx   (graphics + sound)
```

## What the original ROM is

- 16 KB 6502 cartridge image, mapped at `$8000–$BFFF` (KERNAL intact at `$C000`).
- ~5.6 KB of code + ~10.5 KB of data (custom charset, sprite graphics, tables).
- A real-time action game: defend three starbases from Klingon raiders while
  piloting the Enterprise. Screen = supplies readout + overhead scanner +
  (in the original) a first-person forward viewer.

Key facts recovered from the disassembly (addresses are `$8000`-based):

| ROM feature | Where |
|---|---|
| 3 starbase slots to defend | base state `$2088..$208A`, `$2096`, `$20AC` … |
| up to 8 enemies on the scanner | enemy slots `$210A` / `$2115` / `$2128` |
| up to 10 projectiles in flight | entity slots `$214E..` |
| 16 enemy types, chosen at random | tables `$9DE7/$9DF7/$9E07/$9E17`, random source = SID noise `$D41B` |
| VIC-II register shadow | `$2000–$202E` copied to `$D000` by the IRQ handler |
| 24-bit BCD score | `$05/$06/$07`, drawn as digits at screen row 0 |
| damage model | shields → torpedoes → warp power → hull |
| docking to refuel | check around `$9700` |
| sector / wave progression | sector counter `$ED` |
| text screen | `$4000` (40×25) + colour RAM `$D800` + VIC sprites |

## What these ports are (and are not)

**These are reimplementations of the game's rules, not emulators.** Running the
ROM byte-for-byte would require a full 6502 + VIC-II + SID + CIA emulator (a
different, larger project). Instead, the game logic was extracted from the
disassembly and rewritten in clean C. Each enemy type's hit points, speed and
behaviour were derived from the cartridge's parameter tables during analysis
and are embedded in the sources as plain values — so the same 16 random types
behave as they did on the real machine.

## Build & run

```sh
make          # both versions (-O2, with debug symbols)
make mini     # smaller binaries (-Os -flto -s, ~40% smaller)
make clean
```

Or build manually:

```sh
# plain TUI version (ncurses only)
gcc -O2 -o star_trek-tui star_trek-tui.c -lncurses
./star_trek-tui

# enhanced graphics + sound version (ncurses + pthread)
gcc -O2 -o star_trek-gfx star_trek-gfx.c -lncurses -lpthread
./star_trek-gfx
```

Note on size: a minimal dynamically-linked C executable costs ~14 KB on a
typical toolchain before any game code (ELF + dynamic-linking tables), so the
binaries cannot approach the 16 KB ROM's size — the ROM is a bare cartridge
image with no OS overhead. The game's actual code+data is ~7 KB (tui) /
~11 KB (gfx); `make mini` removes everything removable.

Requirements: `ncurses` headers. The gfx version also uses `pthread` and streams
audio to `aplay` (ALSA utilities). If you have no audio device, run the gfx
version with `ST_NOAUDIO=1` to skip sound entirely.

## Controls (both versions)

| Key | Action |
|---|---|
| arrow keys | steer the Enterprise |
| `space` | phasers — instant, short range, one target, unlimited |
| `t` | photon torpedo — projectile, limited, powerful |
| `w` | warp burst — fast move, limited |
| `p` | pause / unpause — everything freezes |
| `m` | mute / unmute sound *(gfx version only)* |
| `q` | quit — asks `QUIT? (Y/N)` first, so an accidental press can't end a run |

Dock (move onto) a starbase to restore shields / torpedoes / warp power.
The three starbases are placed at random each game (kept ≥ 1/4 of the screen
from the edges and well apart from each other). Game over when the Enterprise
is destroyed or all starbases are lost; the end screen then shows the reason
and final score and asks `REPEAT? (y/r)  QUIT? (q)` — only those keys are
accepted, so stray gameplay presses can't dismiss it. Both versions also show
an on-screen legend mapping every scanner symbol to its name and point value.

## The gfx version's upgrades

- **Graphics:** Unicode glyphs (▲▼◀▶ ship, ⬢ starbase, ◉ saucer, ● meteor,
  ✦ Nomad), a box-drawing framed tactical display, a dim starfield, a colour
  palette (C64 VIC-II hues in 256-colour terminals), block-character supply
  gauges, phaser-beam and explosion animations, and blinking damage warnings.
- **Sound:** a small SID-style audio engine. Square / noise / sweep voices are
  synthesised in real time by a background thread and streamed as raw PCM to
  `aplay`. This mirrors the C64's MOS 6581 SID chip — fitting, since the
  original's enemy-spawn randomness came from the SID's noise register.
  Effects: phaser zap, torpedo launch, explosion, hit, dock chime, warp sweep,
  wave chime, game-over descent.

## Repository layout

| File | Purpose |
|---|---|
| `star_trek-tui.c` | plain terminal version |
| `star_trek-gfx.c` | enhanced graphics + sound version |
| `tools/dis6502.py` | 6502 disassembler + string finder written for this project |
| `tools/rdis.py` | recursive-descent disassembler (builds the code map) |
| `Makefile` | build (`make` / `make mini` / `make clean`) |

Binaries are not committed (build them as shown above). The ROM image and the
disassembly output (`disasm.txt`, `code.txt`) are **deliberately not part of
this repository** — they are copyrighted/derivative artifacts of the cartridge.
They are kept locally (see `.gitignore`).

## Reproducing the analysis

The analysis tools (`tools/dis6502.py`, `tools/rdis.py`) are included; the ROM
is not. With your own cartridge dump:

```sh
python3 tools/dis6502.py rom.bin --strings     # find text/data
python3 tools/dis6502.py rom.bin > disasm.txt  # full disassembly
python3 tools/rdis.py rom.bin 0x0 0x497 0x7F3  # code map from reset/IRQ/NMI
```

## Legal / licensing

- **Non-commercial fan / learning project.** Not sold, not monetised, and not
  affiliated with or endorsed by Paramount or Sega.
- **No licensed or copyrighted material is included.** This repository
  contains only original code written for this project — no ROM image, no
  disassembly, no original source code, and no assets, graphics or sounds
  from the game. Enemy statistics are functional values derived during
  analysis, not copied data.
- *Star Trek* is © Paramount Pictures; the original 1983 game is © Sega.
  All trademarks belong to their respective owners.

## Honesty / scope notes

- The enemy *archetypes* (which of the 16 types are Klingons / saucers /
  meteors / Nomad) and some balance values (starting supplies, phaser range,
  wave quotas) are reasonable reconstructions informed by the arcade original,
  not byte-exact ROM constants — the ROM's exact tuning is only partially
  recoverable without running it.
- The first-person "forward viewer" of the original is not rendered; the
  scanner view carries the gameplay.
- Starbase positions are randomised each game (spread out, away from the
  edges) — a modern convenience, not a ROM behaviour.