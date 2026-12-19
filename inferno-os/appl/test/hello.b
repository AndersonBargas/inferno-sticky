implement Hello;

# bring-up test: the smallest Dis program (one call to Sys->print)

include "sys.m";
include "draw.m";

Hello: module
{
	init: fn(nil: ref Draw->Context, nil: list of string);
};

init(nil: ref Draw->Context, nil: list of string)
{
	sys := load Sys Sys->PATH;
	sys->print("Hello from Dis on the ESP32\n");
}
