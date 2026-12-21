# Stock Vector-06c floppy boot

This guide covers **boots v3.0**, the 2 KiB ROM in [`boots.bin`](boots.bin)
(V6EMUL preset `default1`). See the [original notes](boots.txt) for other
boot devices and keyboard modes. The 32 KiB [`boot.bin`](boot.bin) is a
different ROM (v4.5, preset `default2`; [original notes](boot.txt)).
The disk layout and procedure below were tested with v3.0 in V6EMUL,
not with v4.5 or on physical hardware.

## What goes on the floppy

The firmware loads a contiguous block of raw sectors from the beginning
of drive A. It does **not** look up a filename, read the MicroDOS directory,
or require RDS. Think of the disk as two independent parts:

```text
Disk image (byte offsets; not RAM addresses)

  $0000          $0080                        $A000
    |              |                            |
    v              v                            v
    +--------------+---------------+------------+-------------------+
    | Boot header  | Program bytes | Reserved   | MicroDOS          |
    | (128 bytes)  | + zero padding| space left | directory + files |
    +--------------+---------------+------------+-------------------+
    <------ 40 reserved sectors (40 KiB) ------->
    <--- N sectors read by firmware -->
```

Each sector is 1,024 bytes. These are the fields the v3.0 floppy loader uses:

| Disk offset | Contents |
|---|---|
| `$0004` | Number of sectors to load, **including sector 1**. Compute it as `(128 + program_size + 1023) / 1024` with integer division. |
| `$001F` | Header checksum: add `$66` to the sum of bytes `$0000` through `$001E`, keeping only the low 8 bits. The checksum byte itself is not part of the sum. |
| `$0080` | First byte of the flat program. Assemble or link it to run at RAM `$0100`. |
| After the program | Zero padding to the end of the last sector counted in `$0004`. |

For a standalone program, the other header bytes can be zero. In that case
the checksum is just `$66 + sector_count` modulo 256. For example, a 7,690-byte
program needs 8 sectors and has checksum `$6E`. Existing system disks can
have additional header fields: include their values in the checksum even
though the stock loader does not interpret them as program metadata.

The first sector can hold 896 program bytes after the header. Larger
programs continue in the next sector; no second-stage loader is needed just
to cross a sector boundary. To leave the MicroDOS directory intact, keep
the program between 1 and **40,832 bytes** (`40 * 1024 - 128`). This is a
disk-layout limit, not a guarantee that your program's code, data, and
stack fit together in RAM. Don't encode a sector count of zero: the ROM
decrements the count after reading each sector, rather than treating zero
as an empty program.

To package such an image with a `v6fdd` build supporting stock boot:

```text
v6fdd --stock-boot game.rom -i LEVEL.BIN -o game.fdd
```

`game.rom` is the application, not the machine firmware. `-i` adds
ordinary directory files that the application can open once it is running.
Omit `-i` if there are no assets. Don't combine stock boot with `--template`,
which starts from a disk whose boot area is already populated.

## What the firmware does

```text
Reset with F1+F2 held                   Restart in RAM
          |                                  |
          v                                  v
  boots.bin runs in ROM              ROM overlay turns off
          |                                  |
  Read sector 1; check header         CPU starts at RAM $0000
          |                                  |
  Re-read N sectors into RAM          JMP $0100
  starting at $0080                         |
          |                          Game starts and can load
  Wait for restart                   its own asset files
```

1. The floppy path writes `JMP $0100` into the RAM underneath the ROM
   overlay at `$0000`. It restores the drive head to cylinder 0 and
   reads sector 1 on side 0 into a scratch buffer at `$DFE0`. If the
   header checksum does not match, it returns to the ROM's reset entry.
2. With a valid header, it reads sector 1 **again**, this time to RAM
   `$0080`, and loads subsequent sectors immediately after it in RAM.
   The order is cylinder 0 side 0 sectors 1–5, cylinder 0 side 1
   sectors 1–5, then cylinder 1 side 0, and so on. The count at offset
   `$04` says when to stop. The initial header check does not consume
   one of the counted reads.
3. Disk offset `$0080` maps to `$0080 + $0080 = $0100` in RAM. At this
   point the program has been **loaded but has not run**. In tested
   V6EMUL operation, the firmware remains mapped and waits. Restart
   in RAM makes the CPU fetch the jump at `$0000`. After that the
   application can install its interrupt handler in RAM at `$0038`
   as usual.

## Try it in V6EMUL

1. Select the `default1` ROM preset (`--boot-rom default1`) or point the
   emulator at [`boots.bin`](boots.bin). Mount the new image in drive A.
2. Hold **F1+F2** while triggering **Reset** (F11 in V6EMUL). Let the
   firmware finish loading and release F1+F2.
3. Trigger **Restart** (F12 in V6EMUL) to run from RAM. A second **Reset**
   maps the firmware again instead of starting the application.

If the firmware keeps trying to load but never reaches the wait state,
check the boot drive, sector count, and checksum. If it loads but the
program does not run, verify the Restart action and compare the program's
first instruction at disk offset `$0080` with RAM `$0100`.

## Finding the relevant instructions

The [8080 disassembly](boots-v3.0-disassembly.txt) is a linear listing of
all 2,048 ROM bytes. Some bytes are tables or strings rather than code;
the listing does not try to label all such regions.

| ROM address | What to look for |
|---|---|
| `$009A` | Probe for a floppy controller and branch to the floppy loader. |
| `$02B8` | Write the RAM jump to `$0100` and start the floppy path. |
| `$02D7` | Read the first sector into `$DFE0`. |
| `$02E2` | Check the first 32 bytes, using `$66` as the checksum's starting value. |
| `$02FC` | Fetch the sector count from `$DFE4`, then load into `$0080`. |
| `$030B` | Decrement the count, advance the sector, and switch side or step the cylinder as necessary. |
| `$0343` | Read one sector with the WD1793 controller. |
| `$00B5` | Firmware wait loop reached after a successful load. |
