implement Imgfill;

#
# imgfill N: takes all the memory for images but one block of N KB, says so,
# and keeps it until it is killed.  scripts/sleeptest-qemu.py puts the device
# to sleep with it: there is no memory for the window of the sleep screen.
#

include "sys.m";
	sys: Sys;
include "draw.m";
	draw: Draw;
	Display, Image, Rect: import draw;

Imgfill: module
{
	init:	fn(nil: ref Draw->Context, argv: list of string);
};

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	draw = load Draw Draw->PATH;
	n := 0;
	if(argv != nil && tl argv != nil)
		n = int hd tl argv;
	d := Display.allocate(nil);
	if(d == nil){
		sys->print("imgfill: no display: %r\n");
		return;
	}
	hole: ref Image;
	if(n > 0)
		hole = block(d, n);
	l: list of ref Image;
	kb := 0;
	for(size := 64; size > 0; size /= 4)
		while((i := block(d, size)) != nil){
			l = i :: l;
			kb += size;
		}
	hole = nil;
	d.image.flush(Draw->Flushnow);	# the free goes with the next message
	sys->print("imgfill: %d KB taken, %d left\n", kb, n);
	for(;;)
		sys->sleep(60*1000);
}

block(d: ref Display, kb: int): ref Image
{
	{
		return d.newimage(Rect((0, 0), (1024, kb)), Draw->GREY8, 0, Draw->White);
	}exception{
	"*" =>
		return nil;
	}
}
