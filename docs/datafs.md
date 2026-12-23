# `/data` and power loss

`/data` (`#P`, `os/esp32s3/ramfs.c`) is a tree in RAM and a log of its changes
in the `data` partition of the flash (1.94 MB, 496 sectors). The boot replays
the log. This page is what a power loss, a reset or a crash can do to it
(issue #143).

`os/port/devlogfs.c`, the logfs of Inferno, is not in the image.

## What holds

| operation | after a power loss in the middle |
|---|---|
| create, remove, truncate | done or not done |
| rewrite of a file (create over it or `OTRUNC`, one write, close) | the old contents or the new ones, whole, never an empty or mixed file |
| later writes to the same open file, appends | the records already written stay: up to 3 KB each, in order |
| rename of a file or folder (`wstat`, `mv` in the same folder) | the old name or the new one |
| install, update or removal of an app ([`apps/README.md`](../apps/README.md)) | the old version or the new one, whole |
| `echo compact > /data/ctl` | every file as it was |

So a program that saves a settings file should write it with **one** `write`.
With several, a power loss after the first leaves the new file cut short.

## How

- Every record has a sum; one cut in the middle is dropped at the replay. Each
  record is read back after it is programmed.
- The truncate of a rewrite goes to the log only with the first write, both
  marked as one group (byte 6 of the record header, byte 7 counts), and the
  replay takes the group whole or not at all. Until then the old contents stay
  in RAM too: if the log is full, the file goes back to them. A kernel from
  before this ignores the marks and reads the same log.
- A rename is one record. A kernel from before it ignores that record: if an
  update goes back to such a kernel, what was renamed since the last `compact`
  shows up under its old name.
- `compact` writes the live tree at the end of the partition, reads it back,
  and only then erases the log and moves the copy to the start. The last
  sector holds a mark for each stage. At the next boot an unfinished copy is
  thrown away and an unfinished move is finished (`datafs: compact:
  interrupted, ...` on the console; it can take as long as the compaction).
- The log stops growing while there is still room for that copy. It then says
  `log full`, and writes fail until a `compact`; nothing already saved is lost.
  This is why less than 1 MB of files fits: some 900 KB.
- A sector left half written or half erased is erased before the log enters it.
  A damaged sector in the middle of the log loses its own records only.

## A log filled by an older kernel

It may have no room for the copy. `compact` then refuses and says how much to
remove. `echo compact force > /data/ctl` does what older kernels always did:
erase the partition and write the tree from RAM. Losing power in those seconds
loses files.

If an update goes back to an older kernel (`docs/ota.md`) exactly between a
power loss in a compaction and the boot that would finish it, that kernel does
not know the marks and may see an incomplete `/data`.

## Tests

- `scripts/test-datafs.sh`: `ramfs.c` on the host over a simulated NOR flash
  that loses power in every program and erase command, four ways each (nothing,
  all, half, a random mixture of bits), and again during the recovery.
- `scripts/powerloss-qemu.py data`: the kernel in QEMU, killed at several moments of
  a compaction.
- `scripts/powerloss-qemu.py app`: the swap of an app's versions, on `/data` and
  on the card's file system (kfs, on a RAM disk): every state a power loss can
  leave, then the kernel killed at several moments of a reinstall on `/data`.

All run in CI. None is a real chip losing power.
