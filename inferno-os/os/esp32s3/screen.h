/*
 * Screen driver interface for devdraw (subset of the other ports'
 * screen.h): framebuffer in RAM, 8 bits per pixel, grayscale.
 */
extern uchar*	attachscreen(Rectangle*, ulong*, int*, int*, int*);
extern void	flushmemscreen(Rectangle);
extern void	getcolor(ulong, ulong*, ulong*, ulong*);
extern int	setcolor(ulong, ulong, ulong, ulong);
extern void	blankscreen(int);
extern void	fbdump(void);
