# Chess (wm/chess and TinyPawn)

`wm/chess` plays chess against the Sticky. It is an optional app of the
Virgil catalog (apps/catalog), not part of the image: it carries its two
modules and the network's weights.

## The engine

The Sticky plays with **TinyPawn** ([Xtardy/tinypawn](https://github.com/Xtardy/tinypawn),
MIT, Xavier Tardy; the model comes from Deven Joshi's
[pawn](https://github.com/d3xvn/pawn)). It does not search: a
0.88M-parameter transformer looks at the 64 squares once and scores every
legal move, and the best score is played. Like a club player in a blitz
game it plays on intuition: natural development, sacrifices it senses
rather than computes, and now and then a blunder an engine with search
would never make. The same model plays as
[David8266](https://lichess.org/@/David8266) on Lichess, about 1730 blitz.

Why TinyPawn and not [TinyChess](https://github.com/Timmy6942025/tinychess)
(a fork of Folkert van Heusden's Dog, also MIT): TinyPawn is one engine in
about a thousand lines of C, with a fixed cost per move (one forward pass,
~56 million integer multiply-adds) that ports to Limbo as it is. TinyChess
is a C++ alpha-beta search with NNUE, an opening book and tablebases
(~88k lines with libchess), tuned for native SIMD code at ~15k nodes per
second on the S3; in Limbo it would search an order of magnitude fewer
nodes and lose most of its strength.

`inferno-os/appl/sticky/chess/tinypawn.b` (`module/tinypawn.m`) is the
port:

* the position code of `engine/chess_pos.c`: FEN, legal moves, make,
  hash, and the network's encoding (seen from the side to move, queen
  promotions only);
* the int8 inference of `engine/pawn_int8.c`, its portable path, operation
  for operation: shifted bytes (`v^0x80`, which is how Limbo reads a byte
  anyway) and the `sum(a'b') - 128(Sa+Sb) - 16384n` correction, Q8
  attention with the table exp, the block-floating residual, SwiGLU;
* the move choice of `engine/uci.c`: the policy's best move, but when the
  side to move is winning (over 60%) a move that repeats a position of the
  game is skipped.

The weights file, `david.bin` (955,504 bytes, release v1, sha256
`06b2283e…46017`), is read whole into memory; the int8 rows are flipped
to shifted bytes once at load, and their row sums kept.

### How close it is to the C engine

The integer work is identical. The few float steps (RMS factors, QK-norm,
the small GAB and value MLPs, scales) run in Limbo's `real`, an IEEE
double, where the C engine uses float. So a score can differ in its last
bits, and very rarely a near tie flips. Checked with
`appl/sticky/chess/tpcheck.b` in QEMU against `tools/tinypawn/ref.c` (the C
engine) on 139 positions of TinyPawn's `ref/test.fen` (every ninth line):
**138 pick the same move**; the other is a tie of 13.59 against 13.54 in
the logits. The value head differs by 0.005 on average (logit units). The
move generator gives perft 3 = 97862 on "kiwipete", as it should.

The first twelve lines of `ref/test.fen` (an opening, where moves are
close) are a harder sample: 10 of 12 pick the same move, and the two that
differ are near ties (1.447 against 1.437 and 1.235 against 1.216 in the
logits).

### Speed

Almost all of a pass is int8 dot products (~55 million multiply-adds).
In Dis each one is several bounds-checked instructions, so in Limbo they
ran 30 to 100 times slower than in C. They now go to `$Qmat`
(`module/qmat.m`, `libinterp/qmat.c`), a builtin module of one function:
`mul(w, wo, rows, n, y, ntok, out)`, the raw sums of shifted bytes with
the same 2x2 blocking; the correction stays in Limbo. If the module is
not there (an older kernel), `tinypawn.b` falls back to its own loop.
The results are bit for bit the same as the Limbo loop (the twelve lines
above, compared in QEMU with and without `$Qmat`).

In QEMU with the JIT a pass went from 4.6 s to 2.2 s. QEMU does not keep
the chip's timing, so that ratio says little about the device, where the
Dis loop was relatively slower and the gain should be larger; the device
number is still to be measured (`tpcheck` prints it per position). The
next step, if the device needs it, is the S3's 128-bit SIMD (PIE,
`EE.VMULAS.S8.ACCX`, 16 products an instruction) inside `qmat.c`; QEMU
does not emulate those instructions, so that has to be tested on a
device.

## The app

Made like Virgil (the house style in [`wm-home.md`](wm-home.md)):

* one header line that is the status: *Your move*, *Thinking...*,
  *Check: your move*, *Checkmate: you win*, *Draw: threefold repetition*;
* the board on the left (8 squares of `(H - header)/8` px: 22 at 2x, 44
  at 1x), tap a piece and then where it goes; the picked piece gets a
  thick frame, its moves a dot (or corners on a capture), the last move a
  thin frame on both squares, a king in check a thick one;
* a column of four rows on the right: *New game*, *Switch sides*, *Undo*
  (takes back your move and the reply), and the last moves in algebraic
  notation with the Sticky's estimate ("Sticky: 54% to win");
* a pawn that reaches the last rank turns the column into Queen, Rook,
  Bishop, Knight (you can underpromote; the engine only promotes to a
  queen, as TinyPawn does);
* ink on paper: dark squares are a 25% stipple, pieces are polygons on a
  64x64 grid scaled to the square (white ones paper with an ink outline,
  black ones solid ink), so they stay crisp at both scales without a font
  or a copied piece set;
* the engine thinks in a process of its own, so the window stays alive;
* the game is saved after every move in `/data/apps/chess/game` (the side,
  then the moves), and comes back when the app is opened again.

Draws are found by stalemate, the fifty-move rule, threefold repetition
and bare kings (or one minor piece).

## Files

| file | what |
|---|---|
| `inferno-os/module/tinypawn.m` | the engine's interface |
| `inferno-os/appl/sticky/chess/tinypawn.b` | the engine |
| `inferno-os/module/qmat.m`, `inferno-os/libinterp/qmat.c` | `$Qmat`, the int8 products in C (in the kernel) |
| `inferno-os/appl/sticky/chess/chess.b` | the window |
| `inferno-os/appl/sticky/chess/tpcheck.b` | the check against the C engine, and perft |
| `inferno-os/appl/sticky/chess/NOTICE` | TinyPawn's licence |
| `tools/tinypawn/ref.c` | the C side of the check |

Installed, the app lives in `/n/sd/apps/chess/`: `dis/wm/chess.dis`,
`dis/lib/tinypawn.dis`, `david.bin`, `NOTICE` and `game` (the saved game).
Virgil starts it with that folder as the current directory. `wm/chess
<file>` takes the weights from another file; otherwise it tries
`david.bin` in the current directory, the app folders, then
`/lib/chess/david.bin`.

## Where the weights live

`/data` is the persistent ramfs (`os/esp32s3/ramfs.c`): at most 256 KB a
file and 1 MB in all, so the 955 KB `david.bin` does not fit there. The
app (`apps/chess/app`) carries the weights in its package (`fetch` from
the TinyPawn release, checked by SHA-256 when the catalog is built) and
installs on a microSD card formatted for apps, in `/n/sd/apps/chess/`
(`apps/README.md`, `docs/sd-buzzer.md`). Without a card Virgil says the app
needs one.

## The JIT and QEMU

An early build seemed to freeze the VM whenever the engine ran in a
process spawned after the module was loaded (the app's think process, or
a second `tpcheck`). It was not a freeze: the scheduler was fair, but
every slice ran about 50 times slower. The compiled code came from the
ordinary PSRAM pool, and the new process's stack was malloc'd right
after it, in the same 4 KB page. QEMU treats every store to a page that
holds translated code as self-modifying code and takes its slow path, so
each write to the stack frame paid for it. `libinterp/comp-xtensa.c` now
gives module code whole pages of its own and carves the small blocks
(`comvec`, the initialiser and destructor of each type) out of pages that
hold only code. Two `tpcheck` running together now take 8.3 s a position
each (4.2 s alone), and a game in the window answers in seconds. On the
chip a shared page only meant a shared cache line at the edge, which is
harmless, so the device should not have seen the stall; this has not
been checked on a device yet.
