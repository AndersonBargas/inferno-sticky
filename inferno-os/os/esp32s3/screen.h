/*
 * Interface do driver de tela para o devdraw (subconjunto do screen.h dos
 * outros ports): framebuffer em RAM, 8 bits por pixel, tons de cinza.
 */
extern uchar*	attachscreen(Rectangle*, ulong*, int*, int*, int*);
extern void	flushmemscreen(Rectangle);
extern void	getcolor(ulong, ulong*, ulong*, ulong*);
extern int	setcolor(ulong, ulong, ulong, ulong);
extern void	blankscreen(int);
extern void	fbdump(void);
