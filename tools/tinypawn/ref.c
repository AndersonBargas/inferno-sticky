// The C engine's answers, in the format of appl/sticky/chess/tpcheck.b,
// to check the Limbo port (docs/chess.md):
//   gcc -O2 -I$T/engine ref.c $T/engine/pawn_int8.c $T/engine/chess_pos.c -lm -o ref
//   ./ref david.bin test.fen        # or: ./ref -p depth fen
// with T a clone of https://github.com/Xtardy/tinypawn (MIT).
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "pawn_int8.h"
#include "chess_pos.h"
static unsigned char *blob;
static void rd(uint32_t off, void *dst, uint32_t n) { memcpy(dst, blob + off, n); }
void pawn_yield(void) {}
static long perft(pos_t *p, int d) {
    move_t mv[256]; int n = pos_legal(p, mv); if (d == 1) return n;
    long s = 0; for (int i = 0; i < n; i++) { pos_t q = *p; pos_make(&q, mv[i]); s += perft(&q, d - 1); } return s;
}
int main(int argc, char **argv) {
    if (!strcmp(argv[1], "-p")) { pos_t p; pos_set_fen(&p, argv[3]); printf("perft %d %ld\n", atoi(argv[2]), perft(&p, atoi(argv[2]))); return 0; }
    FILE *f = fopen(argv[1], "rb"); fseek(f, 0, SEEK_END); long sz = ftell(f); rewind(f);
    blob = malloc(sz); fread(blob, 1, sz, f); fclose(f);
    void *ws = pawn_ws_new();
    FILE *in = fopen(argv[2], "r"); char line[256]; int k = 0;
    while (fgets(line, sizeof line, in)) {
        line[strcspn(line, "\n")] = 0;
        pos_t p; pos_set_fen(&p, line);
        uint8_t b[64]; int c, e; uint16_t idx[256]; move_t mv[256]; float lg[256], v;
        int n = pos_encode(&p, b, &c, &e, idx, mv);
        if (n < 1) { printf("R %d none\n", k++); continue; }
        pawn_forward(rd, ws, b, c, e, idx, n, lg, &v);
        int best = 0; for (int i = 1; i < n; i++) if (lg[i] > lg[best]) best = i;
        char u[6]; pos_uci(mv[best], u);
        printf("R %d %s %d %d\n", k++, u, (int)lroundf(v * 10000), (int)lroundf(lg[best] * 10000));
    }
}
