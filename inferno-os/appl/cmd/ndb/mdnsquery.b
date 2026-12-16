implement Mdnsquery;

#
# ask ndb/mdns: ndb/mdnsquery sticky.local, ndb/mdnsquery _styx._tcp
#

include "sys.m";
	sys: Sys;
include "draw.m";
include "arg.m";

Mdnsquery: module
{
	init:	fn(nil: ref Draw->Context, argv: list of string);
};

init(nil: ref Draw->Context, args: list of string)
{
	sys = load Sys Sys->PATH;
	net := "/net";
	arg := load Arg Arg->PATH;
	arg->init(args);
	arg->setusage("ndb/mdnsquery [-x net] name [ip|ipv6|srv|txt|ptr|svc|all]");
	while((o := arg->opt()) != 0)
		case o {
		'x' =>	net = arg->earg();
		* =>	arg->usage();
		}
	args = arg->argv();
	if(args == nil || len args > 2)
		arg->usage();
	arg = nil;
	name := hd args;
	qtype := "ip";
	if(name != nil && name[0] == '_')
		qtype = "svc";
	if(tl args != nil)
		qtype = hd tl args;

	fd := sys->open(net+"/mdns/query", Sys->ORDWR);
	if(fd == nil){
		sys->fprint(sys->fildes(2), "mdnsquery: can't open %s/mdns/query: %r (is ndb/mdns running?)\n", net);
		raise "fail:open";
	}
	if(sys->fprint(fd, "%s %s", name, qtype) < 0){
		sys->fprint(sys->fildes(2), "mdnsquery: %s %s: %r\n", name, qtype);
		raise "fail:query";
	}
	sys->seek(fd, big 0, Sys->SEEKSTART);
	buf := array[512] of byte;
	while((n := sys->read(fd, buf, len buf)) > 0)
		sys->print("%s\n", string buf[0:n]);
}
