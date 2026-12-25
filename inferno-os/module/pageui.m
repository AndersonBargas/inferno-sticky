# What an app with pages shares: the arithmetic of a scroll bar that
# moves by whole rows, and the message box inside the window
# (appl/sticky/lib/pageui.b; docs/wm-home.md).
Pageui: module
{
	PATH:	con "/dis/lib/pageui.dis";

	init:	fn(font: string);	# the font of the box

	# the first item after a scroll bar's command ("moveto 0.5",
	# "scroll 1 unit", "scroll -1 page"): there are total items, shown
	# of them fit, and a row holds step of them
	scroll:	fn(args: string, first, shown, total, step: int): int;
	clamp:	fn(first, shown, total, step: int): int;
	# move the slider of scroll bar w
	setbar:	fn(t: ref Tk->Toplevel, w: string, first, shown, total: int);

	# Show text in a box in the middle of r (screen coordinates), over
	# the window, with a button if button is not nil: a tap on it sends
	# cmd on the Tk channel named chn.  A box already up changes its text.
	box:	fn(t: ref Tk->Toplevel, r: Draw->Rect, text, button, chn, cmd: string);
	unbox:	fn(t: ref Tk->Toplevel);
	# the window goes to the task bar, or comes back: so does its box
	hide:	fn(t: ref Tk->Toplevel, on: int);
};
