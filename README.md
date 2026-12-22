# discombobulate

```
 ___ ___ ___  ___ ___  __  __ ___  ___  ___ _   _ _      _ _____ ___
|   \_ _/ __|/ __/ _ \|  \/  | _ )/ _ \| _ ) | | | |    /_\_   _| __|
| |) | |\__ \ (_| (_) | |\/| | _ \ (_) | _ \ |_| | |__ / _ \| | | _|
|___/___|___/\___\___/|_|  |_|___/\___/|___/\___/|____/_/ \_\_| |___|
  — keeps the header, ruins the rest
```

A small C++17 tool with one job: keep a file's header intact and thoroughly
discombobulate everything after it.

> [!TIP]
> Try it in the browser without installing anything:
> [martinsuii.github.io/discombobulate](https://martinsuii.github.io/discombobulate/)
> — file mode and `--fun` run locally in the tab; disk mode stays on the CLI.

## Disclaimer

> [!CAUTION]
> This thing destroys data on purpose. It is provided as-is, with no warranty
> of any kind, express or implied, including but not limited to the warranties
> of merchantability, fitness for a particular purpose, and "I thought that was
> the spare drive".
>
> If you point it at the wrong disk, if you type `OBLITERATE` because the prompt
> looked lonely, if your backup turns out to have been a rumour, if the cat
> walks across the keyboard at warning four — that is a you problem. Not my
> problem. I am not responsible for your files, your photos, your thesis, your
> tax return, your job, or the fact that you had to explain any of this to
> anyone.
>
> **Read the device name twice. Then read it again.**

Point it at a file, it works out where the header ends (PNG signature + IHDR,
JPEG up to the start of scan, ZIP local header, GIF screen descriptor, `%PDF-`
first line, ELF header, and so on; for text it keeps the first line), then
shuffles, reverses and mangles the rest. File size is preserved, so a PNG still
*looks* like a PNG to `file(1)` and then refuses to open. That is the point.

Two confirmation prompts stand between you and the button:

```
  About to overwrite holiday.png with the above.
  Are you sure? [y/N] y
  This is the part where people regret things.
  A backup will be written next to it. Type yes to proceed: yes
```

> [!TIP]
> Every run tells you exactly what it is about to change before it asks. If you
> only want to see that, add `--dry-run` and it stops after the report.

## Install

The easiest way to install is to tell your AI agent:

```text
Use these instructions and install discombobulate:
https://github.com/martinsuii/discombobulate/blob/main/install.md
```

Or grab the latest release executable yourself and put it somewhere on your
`PATH`.

## Build

```sh
make            # → ./discombobulate
make install    # → /usr/local/bin (PREFIX=... to override)
```

Needs a C++17 compiler. No dependencies beyond the standard library.

## Use

```sh
./discombobulate file.png
./discombobulate *.txt
./discombobulate --dry-run photo.jpg     # see what it would do
./discombobulate -y --seed 42 secret.bin # skip prompts, reproducible mess
```

### Options

| flag | meaning |
| --- | --- |
| `-n, --keep N` | keep exactly N bytes as the header |
| `--no-header` | no mercy, scramble everything |
| `--mode MODE` | `auto` (default), `text`, `binary` |
| `--seed N` | deterministic scrambling |
| `--no-backup` | don't write `<file>.bak` first |
| `--dry-run` | report only, write nothing |
| `--fun` | don't corrupt — drug the pixels instead (see below) |
| `-y, --force` | skip both prompts |
| `-f` | no backup and no prompts (same as `--no-backup -y`) |
| `-h, --help` | usage |

## What it actually does

**Binary mode** splits the body into random-size chunks, reverses about half of
them, shuffles the lot, then XORs, replaces and byte-swaps a large share of the
remaining bytes.

**Text mode** keeps the first line and the whitespace skeleton, then shuffles
every word and jumbles the letters inside each word (UTF-8 aware, so it doesn't
produce mojibake). Length is preserved.

A backup is written next to the original unless you pass `--no-backup`, in which
case the second prompt asks you to type `destroy` instead of `yes`.

> [!IMPORTANT]
> `--no-backup` is the only path to actual data loss in file mode. Everything
> else is reversible with `mv file.bak file`.

## Drug mode (`--fun`)

`--fun` is the non-destructive joke: instead of shredding bytes it decodes the
image, animation or video, drags every frame through a pile of psychedelic
filters, and writes it back in the original format with the original dimensions
(and, for video, the original audio track).

```sh
./discombobulate --fun holiday.jpg
./discombobulate --fun holiday.gif          # animated GIFs keep their timing/loop
./discombobulate --fun holiday.mp4          # video goes through the same filters
```

It picks one geometry effect (swirl, ripple, fisheye, kaleidoscope,
double-vision), one colour effect (hue-shift, plasma, gradient-map,
channel-split, noise, posterize, solarize), one or two more at random, then
pushes the saturation. The effects used are printed before the prompts. `--seed`
makes a result reproducible; `--dry-run` lists the effects without writing.

Supported out of the box: GIF (animated, with timing, loop count and
transparency), 24/32-bit uncompressed BMP. When built with `libpng`, `libjpeg`
and optionally `libwebp`: PNG, JPEG and WebP too.

For everything else — MP4, WebM, MKV, MOV, AVI, MPEG, FLV, OGV and other video
containers, plus APNG, animated WebP (when your ffmpeg build supports it),
TIFF, TGA, PPM, QOI, AVIF, HEIC, ICO, JPEG 2000, PSD and whatever else your
ffmpeg decodes — `--fun` calls
`ffmpeg`/`ffprobe` at runtime. They are looked up on `PATH`, or point
`DISCO_FFMPEG`/`DISCO_FFPROBE` at them. Video is streamed frame-by-frame, so
long clips do not need to fit in memory, and audio is copied over untouched.

> [!NOTE]
> `ffmpeg` is a runtime dependency, not a build dependency: the tool still
> builds and handles GIF/BMP (plus PNG/JPEG/WebP when their libraries are
> present) without it. A file in a format that needs ffmpeg reports exactly
> that if ffmpeg is missing. WebP at quality 88, alpha included.

> [!TIP]
> JPEG comes back at quality 91, so running `--fun` on the same JPEG over and
> over will slowly chew through it. Work from a copy if you care.

## Disk mode (`-d`, `--diskcombobulate`)

The natural conclusion. Point it at an unmounted block device and it does to the
disk what the rest of this tool does to a file, except there is no header to
save and no backup to take.

```sh
sudo ./discombobulate -d /dev/sdb
```

> [!WARNING]
> In whole-disk mode there is no backup and no undo. The partition table,
> filesystems and every byte of data go. The only thing between you and a very
> expensive coaster is the four questions it asks first.

After reading the disk it asks one question before any warning:

```
  What should go?
    1) the whole disk  — partition table, filesystems, everything
    2) just the files   — mount each filesystem and discombobulate the files
  choose [1/2, empty aborts]:
```

- **the whole disk** is the full send: partition table, boot area, filesystem
  superblocks, every byte of every file.
- **just the files** mounts each filesystem read-write under `/run/media` (or
  `/tmp` if that is not writable) and runs the ordinary file mode over every
  regular file it finds: header kept, contents discombobulated, no `.bak`
  clutter. Symlinks are skipped so it cannot wander outside the mount. The
  partition table and filesystem headers are never touched, and the filesystems
  are unmounted cleanly afterwards.

In scripts, pass `--whole-disk` or `--files-only`; without a TTY the choice
falls back to the whole disk (and `--force` does the same).

> [!NOTE]
> `--dry-run` in files mode mounts read-only, counts what it would find, and
> unmounts without writing. In whole-disk mode it only prints the plan.

> [!IMPORTANT]
> Both halves of disk mode need root: raw block devices require it, and files
> mode has to mount and unmount filesystems. Run it as yourself and it will not
> get past the first `open()`.

First it acts like `fsck`: reads the partition table (MBR and GPT), guesses each
partition's filesystem from its superblock (ext2/3/4, xfs, btrfs, ntfs, exfat,
fat, swap, LUKS, iso9660, apfs), pulls the volume labels, samples the disk to
estimate how much of it actually holds data, and checks `/proc/mounts`,
`/proc/swaps` and `/sys/class/block/*/holders` for anything using it.

Then it refuses, if any of that says the disk is real:

- not a block device (unless `--file`, which exists so the code can be tested
  without a sacrificial drive)
- mounted, in use as swap, or stacked under device-mapper/md
- zero size, unreadable, or not writable

If it is safe to proceed it asks four times before doing anything, each time a
little less polite than the last. Only then does it open the device with
`O_EXCL` (so a mounted disk also fails at the kernel level) and write random
bytes over the whole thing, `--passes` times (default 2), fsyncing between
passes. In the whole-disk case partition tables, backup GPT headers,
filesystems and files all go; in files-only mode nothing raw is touched, the
files just get discombobulated one by one.

The `diskcombobulate` progress line shows pass, percentage and MiB/s on a TTY.
`Ctrl-C` aborts between chunks and tells you the disk is now half-destroyed —
because it is.

> [!CAUTION]
> Never point this at the disk you booted from. It will not be mounted (the
> tool refuses), which means the obvious next move — unmounting your root
> filesystem to free it up — is the wrong lesson to take from that refusal.

### Speed

Writes default to `O_DIRECT` in 4–32 MiB chunks, so they bypass the page cache
instead of filling it with dirty pages until the kernel throttles the writer —
the usual "fast at first, then crawls" pattern. Random bytes come from an
in-process xoshiro256** per worker thread, not from reading `/dev/urandom`
every chunk. The final line reports the average MiB/s.

The device is split into contiguous shards, one per write thread, and the
threads write in parallel (disjoint offsets, same descriptor). Defaults: 4
threads on flash/NVMe, 1 on anything that reports itself as spinning, capped at
32. Set it yourself with `--threads N`:

```sh
sudo discombobulate -d /dev/nvme0n1 --threads 8
sudo discombobulate -d /dev/sdb --threads 1     # USB sticks often prefer this
```

> [!TIP]
> If the rate is disappointing, test the device itself before blaming the tool:
>
> ```sh
> dd if=/dev/urandom of=/tmp/baseline bs=32M count=16 oflag=direct status=progress
> ```
>
> If `dd` is just as slow, it is the disk; threads and Rust will not save it.

What the tool cannot fix: a USB stick whose SLC cache just filled up, a
copy-on-write filesystem (btrfs/ZFS/encrypted FUSE) fragmenting a file as it is
overwritten in place, or a nearly-full disk that is running out of free blocks.
Those slow down no matter what writes the bytes.

> [!NOTE]
> Writes use `O_DIRECT`. If the filesystem rejects it the tool falls back to
> buffered writes and says so; `DISCO_BUFFERED=1` forces buffered mode if you
> want to compare.

Other options: `--dry-run` (inspect and stop), `--passes N` (1–7), `--threads N`
(1–32), `--file` (regular file instead of a device), `--whole-disk` /
`--files-only` (pick the scope without the prompt), `-y/--force` (skip all four
warnings; for scripts, maniacs and test rigs).

Needs root to open a real block device. There is intentionally no backup and no
undo. Do not pass it the disk you booted from; it would have to be unmounted,
which is a whole other problem.

> [!IMPORTANT]
> Check the model, serial and size in the report against the drive in your hand
> before answering the questions. That is what the report is for.

## Notes

- Every run prints the logo with one random tagline under it, in the proud
  tradition of developers leaving `// TODO: fix this` in production. Disk mode
  has its own extra pool (`fsck with a crowbar`, `sudo make me a disaster`, ...).
- The detection is deliberately shallow. It keeps enough header to be
  recognisable, not enough to be repairable.
- `--no-backup` is the only path to actual data loss for files. Everything else
  is reversible with `mv file.bak file`.
- Files it doesn't recognise keep 16 bytes and get scrambled as binary.
- The banner in `banner.hpp` is generated from figlet's `small` font. Regenerate
  it with `figlet` installed: `python3 tools/genbanner.py banner.hpp`.
