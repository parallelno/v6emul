# CLI Reference

## Usage

```
v6emul [OPTIONS]
```

## Modes

v6emul operates in one of three modes depending on the flags provided:

| Mode | Trigger | Behavior |
|------|---------|----------|
| **Banner** | No mode flags | Prints usage hint and exits |
| **Test** | `--halt-exit`, `--run-frames`, `--run-cycles`, or `--keystrokes` | Loads ROM, runs headlessly, prints results to stdout, exits |
| **Server** | `--serve` | Starts TCP IPC server, runs emulation, accepts client connections |

## Options

### ROM Loading

| Flag | Type | Default | Description |
|------|------|---------|-------------|
| `--boot-rom <path\|preset>` | string | *(none)* | Boot ROM mapped at address `0x0000` on startup and after `RESET`. Accepts a file path or a preset name: `default1` → `res/boot/boots.bin`, `default2` → `res/boot/boot.bin` |
| `--rom <path>` | string | *(none)* | Path to a ROM file to load into emulator memory |
| `--load-addr <addr>` | int | `0x100` | Memory address to load the ROM at. Supports hex (`0x100`) and decimal (`256`) |

### FDD (Floppy Disk) Loading

| Flag | Type | Default | Description |
|------|------|---------|-------------|
| `--fdd <path>` | string | *(none)* | Path to a floppy disk image to mount |
| `--fdd-drive <N>` | int | `0` | FDD drive index (0–3) |
| `--fdd-autoboot` | flag | — | Reset and boot from the mounted floppy disk |

`--fdd` loads a floppy disk image file, pads or truncates it to the standard FDD size (819,200 bytes), and mounts it on the specified drive. With `--fdd-autoboot`, the emulator performs a `RESET` after mounting so the boot ROM (if present) can boot from the floppy.

`--boot-rom` loads a ROM overlay through the core memory subsystem. It is active at startup and after `RESET`, and it is disabled by `RESTART`. In test mode, `--rom` still loads into RAM and switches execution into RAM mode before running.

Instead of a file path, `--boot-rom` accepts two built-in presets:

| Preset | File | Description |
|--------|------|-------------|
| `default1` | `res/boot/boots.bin` | "boots" v3.0 — 2 KB universal boot loader for a 2 KB ROM (К573РФ5) |
| `default2` | `res/boot/boot.bin` | "boot" v4.5 — 32 KB universal boot loader for a 32 KB ROM (К573РФ8) |

Any other value is treated as an explicit file path. Preset paths are resolved relative to the current working directory first, then relative to the emulator executable's directory (the same lookup used for explicit file paths).

### Execution Control

| Flag | Type | Default | Description |
|------|------|---------|-------------|
| `--serve` | flag | — | Start the TCP IPC server |
| `--speed <speed>` | string | *(normal)* | Execution speed: `1%`, `20%`, `50%`, `100%`, `200%`, `max` |
| `--color-format <fmt>` | string | `abgr` | Pixel format for `GET_FRAME_RAW`: `abgr` or `argb` |
| `--frame-mode <mode>` | string | `bordered` | Frame region returned by IPC: `full`, `bordered`, `borderless` |
| `--tcp-port <port>` | int | `9876` | TCP port for the IPC server |

Server mode leaves stdout unbuffered so redirected consumers receive server diagnostics and Lua `print()` output while emulation is running.

### Debug Keyboard Input (Test Mode)

| Flag | Type | Default | Description |
|------|------|---------|-------------|
| `--keystrokes <sequence>` | string | *(none)* | Play a sequence of keys and pauses in emulated time. Pass it directly as one quoted argument, not a filename. |

```bash
v6emul --rom game.rom --keystrokes "W:5, 10, AR:.250, [AU, AR]1, [Shift, W]:.5, Enter"
```

Steps are comma-separated. Whitespace and key-name case are ignored.

- `W:5` holds W for five emulated seconds. Durations are positive decimal seconds; `.250` is valid.
- `10` waits ten seconds with no keys held.
- `[Shift,W]:.5` holds both keys together for half a second. A chord can also use `[AU,AR]1` without the colon.
- `Enter` (or `[Shift,W]`) taps the key or chord for 20 ms, followed by 20 ms with no keys held. For separate timed presses of the same key, put a pause between them.

Keys include `A`–`Z`, `NUM_0`–`NUM_9`, `Space`, `Enter`, `Tab`, `Backspace`,
`Esc`, `Shift`, `Ctrl`, `Alt`, `F1`–`F8`, and `Up` (`AU`), `Down` (`AD`),
`Left` (`AL`), and `Right` (`AR`). Use `NUM_1` rather than `1` for a digit tap;
a number on its own is always a pause.

Playback begins when the headless run starts, after loading startup files.
Timing is independent of `--speed` and rounded to instruction boundaries.
Without an explicit stop flag, the run ends when the sequence finishes.
With one, that stop condition controls the run: it may cut playback short or
let execution continue after the last key is released. `--keystrokes` cannot
be combined with `--serve`.

### Screenshot (Test Mode)

| Flag | Type | Default | Description |
|------|------|---------|-------------|
| `--screenshot <path>` | string | *(none)* | Store a screenshot in a file on exit; the format is selected by the extension |

`--screenshot` writes one image after a headless run stops through `--halt-exit`,
`--run-frames`, `--run-cycles`, or the end of a `--keystrokes` sequence. It is not available in server-only mode.
Supported extensions are `.bmp` and `.jpg` (case-insensitive); `.jpeg` is not
accepted. JPEG images are written with quality 90. Existing files are
overwritten. The parent directory must already exist.

The image contains the active display area only, independent of
`--frame-mode` and `--color-format`:

- 256-color display mode: 256×256 pixels.
- 512-color display mode: 512×256 pixels.

The capture uses the frame buffer at the exact stopping point. If execution
stops in the middle of a frame, the image may contain a partially updated frame.

### Stop Conditions (Test Mode)

| Flag | Type | Default | Description |
|------|------|---------|-------------|
| `--halt-exit` | flag | — | Exit on first HLT instruction |
| `--run-frames <N>` | int | `0` | Run for N frames then exit |
| `--run-cycles <N>` | int | `0` | Run for N CPU cycles then exit |

### Dump Flags (Test Mode)

| Flag | Type | Default | Description |
|------|------|---------|-------------|
| `--dump-cpu` | flag | — | Print full CPU state on exit (registers, flags, PC, SP, cycles) |
| `--dump-memory [<start> <end>]` | flag / int list | full 64K | Print RAM dump (hex) on exit |
| `--dump-ramdisk <N> [<start> <end>]` | int list | — | Print RAM-disk N (0–7) contents (hex) on exit |

`--dump-memory` and `--dump-ramdisk` accept an optional half-open range
`[start, end)`: `start` is included, `end` is excluded. Addresses may be
decimal (`256`) or hexadecimal (`0x100`). Passing no range dumps the whole
area:

- `--dump-memory` — the 64 KB main RAM, valid range `0x0000`–`0x10000`.
- `--dump-ramdisk <N>` — RAM-disk `N` (0–7), a 256 KB area (4 × 64 KB pages)
  addressed by offsets `0x00000`–`0x40000` from the start of the disk.

Dumps are printed as hex rows of 16 bytes aligned to 16-byte boundaries by the
row address. The first and last rows may cover only part of the range; bytes
outside the range are printed as spaces so the columns stay aligned.

```
MEMORY:
0000: 3E 42 D3 ED 3E 00 D3 ED 76 00 00 00 00 00 00 00
...
```

Partial range example (`--dump-memory 0x105 0x10B`):

```
MEMORY:
0100:                00 00 00 00 00 00
```

RAM-disk rows use 6-digit offsets (`--dump-ramdisk 1 0x10 0x24`):

```
RAMDISK 1:
000010: 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
000020: 00 00 00 00
```

### Other

| Flag | Type | Default | Description |
|------|------|---------|-------------|
| `--log-level <level>` | string | `info` | Log verbosity: `error`, `warn`, `info`, `debug`, `trace` |
| `--version`, `-V` | flag | — | Print version and exit |
| `-h`, `--help` | flag | — | Print help and exit |

## Examples

### Start IPC server with a ROM

```bash
v6emul --rom game.rom --serve
```

The ROM loads at the default address `0x100`. To load it elsewhere, pass `--load-addr` explicitly:

```bash
v6emul --rom game.rom --load-addr 0 --serve
```

### Start IPC server with a boot ROM

```bash
v6emul --boot-rom default2 --serve
```

### Start IPC server with the 2 KB "boots" loader

```bash
v6emul --boot-rom default1 --serve
```

### Run at maximum speed

```bash
v6emul --rom game.rom --serve --speed max
```

### Headless test: run until HLT, dump CPU state

```bash
v6emul --rom test.rom --halt-exit --dump-cpu
```

### Run for exactly 1000 frames

```bash
v6emul --rom test.rom --run-frames 1000 --dump-cpu
```

### Dump a range of main RAM after HLT

```bash
v6emul --rom test.rom --halt-exit --dump-memory 0x100 0x200
```

### Dump a range of RAM-disk 1 after HLT

```bash
v6emul --rom test.rom --halt-exit --dump-ramdisk 1 0x10 0x40
```

### Dump the full contents of RAM-disk 0 and main RAM

```bash
v6emul --rom test.rom --halt-exit --dump-memory --dump-ramdisk 0
```

### Mount a floppy disk image

```bash
v6emul --boot-rom default2 --fdd game.fdd --serve
```

### Mount a floppy disk on drive 1 and autoboot

```bash
v6emul --boot-rom default2 --fdd game.fdd --fdd-drive 1 --fdd-autoboot --serve
```

### Save a screenshot after 100 frames

```bash
v6emul --rom game.rom --run-frames 100 --screenshot frame.bmp
```

### Save a JPEG screenshot after HLT

```bash
v6emul --rom test.rom --halt-exit --screenshot test.jpg
```

### Use a custom TCP port

```bash
v6emul --rom game.rom --serve --tcp-port 12345
```

### Stream borderless frames (active area only, 512×256)

```bash
v6emul --rom game.rom --serve --frame-mode borderless
```

### Stream full frames including vsync region (768×312)

```bash
v6emul --rom game.rom --serve --frame-mode full
```

### Stream bordered frames (active area + 16px border on each side → 544×288)

```bash
v6emul --rom game.rom --serve --frame-mode bordered
```

## Test Output Format

In test mode, the emulator captures `OUT` instructions to the test port (`0xED`) and prints them to stdout:

```
TEST_OUT port=0xED value=0x42
TEST_OUT port=0xED value=0x00
HALT at PC=0x0105 after 847231 cpu_cycles 1200 frames
```

The exit line reports the stop reason (`HALT` or `EXIT`), the program counter, cycle count, and frame count. This format is consumed by test runners for deterministic assertions.

## Error Handling

- Unknown arguments produce an error message and print the help text.
- Missing required argument values print a requirement message.
- ROM load failures print an error and exit with code 1.
- Boot ROM load failures print an error and exit with code 1.
- FDD image load failures print an error and exit with code 1.
- Invalid `--fdd-drive` values (outside 0–3) print an error and exit with code 1.
- Invalid `--frame-mode` values print an error and exit with code 1.
- Invalid `--dump-memory` / `--dump-ramdisk` ranges (wrong number of addresses, non-numeric address, `start >= end`, or `end` past the dumpable size) print an error and exit with code 1.
- Invalid `--dump-ramdisk` index (outside 0–7) prints an error and exits with code 1.
- `--screenshot` without a path prints an error to stdout, followed by the help text, and exits with code 1.
- Unsupported screenshot extensions, use without a headless stop condition, and image write failures print an error and exit with code 1.
