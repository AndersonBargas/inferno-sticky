implement Servicecmd;

# service: the background services installed from Virgil's catalog
# (module/services.m, apps/README.md)
#
#	service				lists them: name, state, title
#	service start|stop|restart name
#	service status name
#	service auto|manual name	start at boot, or only when asked
#	service set name field [value]	a setting (no value: forget it)
#	service boot			start those set to auto (wm/wmstart)

include "sys.m";
	sys: Sys;
include "draw.m";
include "services.m";
	svc: Services;
	Service: import svc;

Servicecmd: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	svc = load Services Services->PATH;
	if(svc == nil)
		fail(sys->sprint("cannot load %s: %r", Services->PATH));
	if((ie := svc->init()) != nil)
		fail(ie);
	if(argv != nil)
		argv = tl argv;
	if(argv == nil){
		a := svc->all();
		for(i := 0; i < len a; i++)
			sys->print("%s\t%s\t%s\t%s\n", a[i].name, state(a[i]), mode(a[i]), a[i].title);
		return;
	}
	what := hd argv;
	argv = tl argv;
	if(what == "boot"){
		svc->boot();
		return;
	}
	if(argv == nil)
		usage();
	s := svc->lookup(hd argv);
	if(s == nil)
		fail(hd argv+" is not an installed service");
	argv = tl argv;
	e: string;
	case what {
	"start" =>
		e = svc->start(s);
	"stop" =>
		e = svc->stop(s.name);
	"restart" =>
		e = svc->stop(s.name);
		if(e == nil){
			sys->sleep(500);
			e = svc->start(s);
		}
	"status" =>
		sys->print("%s: %s, %s\n", s.name, state(s), mode(s));
		for(l := svc->status(s); l != nil; l = tl l)
			sys->print("%s\n", hd l);
		for(f := s.fields; f != nil; f = tl f){
			v := svc->get(s.name, (hd f).key);
			if(v == nil){
				v = "(not set)";
				if((hd f).required)
					v = "(not set, required)";
			}else if((hd f).secret)
				v = "(set)";
			sys->print("%s: %s\n", (hd f).key, v);
		}
	"auto" =>
		e = svc->setauto(s, 1);
	"manual" =>
		e = svc->setauto(s, 0);
	"set" =>
		if(argv == nil)
			usage();
		key := hd argv;
		fld: ref Services->Field;
		for(f := s.fields; f != nil; f = tl f)
			if((hd f).key == key)
				fld = hd f;
		if(fld == nil)
			fail(s.name+" has no setting "+key);
		v := "";
		for(argv = tl argv; argv != nil; argv = tl argv){
			if(v != nil)
				v += " ";
			v += hd argv;
		}
		if((ce := svc->check(fld, v)) != nil)
			fail(ce);
		e = svc->set(s.name, key, v);
	* =>
		usage();
	}
	if(e != nil)
		fail(e);
}

state(s: ref Service): string
{
	if(svc->running(s.name))
		return "running";
	return "stopped";
}

mode(s: ref Service): string
{
	if(svc->auto(s))
		return "auto";
	return "manual";
}

usage()
{
	sys->fprint(sys->fildes(2), "usage: service [start|stop|restart|status|auto|manual name] [set name field [value]]\n");
	raise "fail:usage";
}

fail(s: string)
{
	sys->fprint(sys->fildes(2), "service: %s\n", s);
	raise "fail:"+s;
}
