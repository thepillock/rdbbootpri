# RDBBootPri

An AmigaOS command that changes partition **boot priorities in the Rigid Disk
Block**, meant to run from the `startup-sequence`.

The Amiga boots from the bootable partition with the highest priority. If you
keep several OS installs (say 3.1 on DH0 and 3.2 on DH1) and swap Kickstart
ROMs, the right partition to boot depends on the ROM in the machine. RDBBootPri
lets the startup-sequence notice the wrong OS has booted, raise the right
partition's priority and reboot:

```
C:Version >NIL: exec.library 47
IF WARN
   ; Not running a 3.2 ROM - make DH0 (3.1) the boot partition
   C:RDBBootPri DH0=2 DH1=0 QUIET REBOOT
ENDIF
```

With three installs, including one for Kickstart 1.3, let RDBBootPri pick by
ROM version instead. Put the same line at the top of every partition's
startup-sequence (no `IF` or `Version` needed, so it works under a 1.3 ROM too):

```
C:RDBBootPri WB1.3@34 WB3.0@39 WB3.1@40 QUIET REBOOT
```

Runs on **Kickstart 1.3 and later**; one binary covers all versions.

> **Status:** host-side tests of the RDB logic pass (see `tests/`), and the
> Amiga code compiles against stand-in 1.3 and 3.x headers. It has **not yet
> been run on real hardware or in an emulator**. Test on a copy of a hardfile
> first and keep a backup of your RDB.

More startup-sequence examples are in [`examples/`](examples): 3.0/3.1,
1.3/3.1 and 1.3/3.0/3.1 switching.

## Usage

```
RDBBootPri <drive>=<pri> [<drive>=<pri> ...] [LIST] [TEST] [REBOOT] [QUIET]
RDBBootPri <drive> [LIST]
```

| Argument | Meaning |
|---|---|
| `DH1=2 DH0=0` | Set boot priorities (-128..127). Several at once, on one drive or several. Use device names (`DH0`) or volume names (`WB3.1`); a trailing colon is fine (`WB3.1:=2`). |
| `WB1.3@34 WB3.0@39 WB3.1@40` | Pick by Kickstart: the partition with the highest exec version not above the running ROM's gets priority 1, the others 0. exec versions: 1.3 = 34, 2.04 = 37, 3.0 = 39, 3.1 = 40, 3.2 = 47. |
| `LIST` | Show every partition on the named drive(s): name, bootable flag, priority, cylinders, the DosType in the RDB and the type the partition was **actually formatted** as, flagging any `MISMATCH`. |
| `TEST` | Dry run: show what would change, write nothing. |
| `REBOOT` | Reboot afterwards, **only if something changed**, so it can't loop. |
| `QUIET` | Only print errors. |

Return codes: **0** changed something (or LIST only), **5** (WARN) everything
was already set, **10** bad arguments or partition not found, **20** device
error, bad RDB checksum or verify failure.

## How it works

1. Finds the DOS device (e.g. `DH1`) and reads its exec device, unit and
   cylinder range from the mount information.
2. Opens that device and finds the `RDSK` block in blocks 0-15.
3. Walks the `PART` list and matches the partition **by cylinder range**, so
   it still works if DOS renamed the device (e.g. `DH0.1`).
4. Changes `DosEnvec[DE_BOOTPRI]` in that one `PART` block, recalculates its
   checksum, writes it, sends `CMD_UPDATE` and reads it back to verify.

Only the priority and checksum longwords of that one block change; the rest
of the RDB is left exactly as it was. A bad checksum, a looping partition list
or a missing RDB stops it before anything is written.

### Kickstart 1.3 support

The source needs only 1.3-era OS definitions, so it builds against either the
1.3 or the 3.x headers, and 2.0+ features are used only when Exec is V36+:

| | Kickstart 2.0+ | Kickstart 1.3 |
|---|---|---|
| Find DOS device | walk `DosInfo->di_DevInfo` under `Forbid()` | same |
| Sector size | `TD_GETGEOMETRY` | assume 512 bytes |
| Reboot | `ColdReboot()` via its exec vector | Commodore's RESET + JMP sequence via `Supervisor()` |

## Building

Recommended: [amiga-gcc](https://codeberg.org/bebbo/amiga-gcc), which ships
the 1.3 headers and uses them with `-mcrt=nix13` (keep that option last):

```
m68k-amigaos-gcc -O2 -o RDBBootPri rdbbootpri.c rdbcore.c -mcrt=nix13
```

A build with `vbcc +aos68k` or `gcc -noixemul` also works, but runs on 2.0+
only. vbcc's `+kick13` target needs the original 1.3 headers.

## Code layout

- `rdbcore.c` / `rdbcore.h`: portable RDB parsing and patching. No Amiga
  headers, values read and written as big-endian bytes, block I/O through a
  callback, so it also builds on a PC (e.g. to patch `.hdf` images).
- `rdbbootpri.c`: the Amiga front end (DOS device lookup, device I/O,
  arguments, reboot).
- `tests/`: host tests. Python builds synthetic RDB images independently of
  the C code, the C core patches them, Python re-checks. Run `tests/run.sh`.

## Notes

- Floppies boot at priority 5: keep hard disk partitions below that.
- A partition must be marked bootable for its priority to matter.
- Changing a partition's DosType in HDToolBox does not reformat it. A
  partition formatted `DOS\3` under 3.x but relabelled `DOS\1` still says
  `DOS\3` on disk, and 1.3 reports "Not a DOS disk". `LIST` shows this.
- Under a 1.3 ROM, the partition that boots must use a filesystem 1.3 can
  read (`DOS\1` FFS, with FFS in the RDB), or it never gets as far as its
  startup-sequence. 1.3's FFS can't read `DOS\3` (international) or newer.
- On 1.3, the disk must be on a controller whose autoboot ROM reads the RDB
  (e.g. A2091/A590).

## Licence

MIT, see `LICENSE`.
