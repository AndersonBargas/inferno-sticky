/*
 * Test of os/metalio-plus/epdimg.c on the host: see test-epdimg.sh.
 * The bus lines are decoded here pixel by pixel, the way the panel
 * takes them, and have to turn one random image into the next.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { Pw = 1216, Ph = 684, Scale = 2, W = Ph/Scale, H = Pw/Scale, Stride = 344,
	Lines = 688, Lbytes = 1 + Pw/4 };

void	epdwant(unsigned char*, unsigned char*, int, int, int, int*);
int	epddrive(unsigned char*, unsigned char*, unsigned char*);

static unsigned char fb[Stride*H], now[Pw/8*Ph], want[Pw/8*Ph], old[Pw/8*Ph];
static unsigned char lines[Lbytes*Lines];
static int nbad;

static void
check(int ok, char *what, int x, int y)
{
	if(!ok && nbad++ < 10)
		fprintf(stderr, "test-epdimg: %s at %d,%d\n", what, x, y);
}

static int
bit(unsigned char *p, int x, int y)
{
	return p[y*(Pw/8) + x/8]>>(7 - x%8) & 1;
}

int
main(void)
{
	int x, y, i, n, moved, c, was, will, white, in;
	int box[4], all[4] = {0, 0, Pw, Ph};

	/* black and white keep their places: a mark in each corner of the screen */
	memset(fb, 0xFF, sizeof fb);
	fb[0] = 0;				/* top left */
	fb[(H-1)*Stride + W-1] = 0;		/* bottom right */
	fb[5*Stride] = 0;			/* left, 5 down */
	epdwant(want, fb, W, H, Stride, all);
	for(y = 0; y < Ph; y++)
		for(x = 0; x < Pw; x++){
			in = x < 2 && y >= Ph-2 || x >= Pw-2 && y < 2
				|| x/2 == 5 && y >= Ph-2;
			check(bit(want, x, y) == !in, "mark", x, y);
		}

	/* a grey is white in as many pixels as it is bright */
	for(i = 0; i < 256; i += 17){
		memset(fb, i, sizeof fb);
		epdwant(want, fb, W, H, Stride, all);
		white = 0;
		for(y = 0; y < Ph; y++)
			for(x = 0; x < Pw; x++)
				white += bit(want, x, y);
		n = (int)((long long)white*255/(Pw*Ph));
		check(abs(n - i) <= 16, "grey", i, n);
	}

	/* updates of random rectangles: only the box changes, and the bus does it */
	srand(1);
	memset(now, 0xFF, sizeof now);
	for(i = 0; i < 50; i++){
		for(n = 0; n < (int)sizeof fb; n++)
			fb[n] = rand()>>7;
		box[0] = rand()%Pw;
		box[2] = box[0] + 1 + rand()%(Pw-box[0]);
		box[1] = rand()%Ph;
		box[3] = box[1] + 1 + rand()%(Ph-box[1]);
		epdwant(old, fb, W, H, Stride, all);
		memcpy(want, now, sizeof want);
		epdwant(want, fb, W, H, Stride, box);
		n = epddrive(lines, now, want);
		moved = 0;
		for(y = 0; y < Lines; y++){
			check(lines[y*Lbytes] == 0, "lead", 0, y);
			for(x = 0; x < Pw; x++){
				c = lines[y*Lbytes + 1 + x/4]>>(6 - x%4*2) & 3;
				if(y >= Ph){
					check(c == 0, "past the panel", x, y);
					continue;
				}
				was = bit(now, x, y);
				will = c == 0 ? was : c == 2;
				check(c != 3, "both ways", x, y);
				check(c == 0 || will != was, "driven for nothing", x, y);
				check(will == bit(want, x, y), "not the image", x, y);
				in = x >= (box[0] & ~7) && x < (box[2]+7 & ~7)
					&& y >= box[1] && y < box[3];
				check(will == bit(in ? old : now, x, y), "box", x, y);
				moved += c != 0;
			}
		}
		check(moved == n, "count", moved, n);
		memcpy(now, want, sizeof now);
	}
	if(nbad){
		fprintf(stderr, "test-epdimg: %d wrong\n", nbad);
		return 1;
	}
	printf("test-epdimg: ok\n");
	return 0;
}
