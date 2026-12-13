# termtest.b -- valida o caminho do terminal da Mesa neste kernel:
# /dev/pipe NAO esta' no devtab (devno 0x7c), entao o stdout do comando
# vai para um arquivo de file2chan (#s), redirecionado pelo proprio sh:
#
#   {cmd} < /dev/null > /mnt/out >[2] /mnt/out
#
#   make rootfs && make image INITMOD=/dis/termtest.dis
implement Termtest;

include "sys.m";
	sys: Sys;
include "draw.m";
include "sh.m";

Termtest: module
{
	init:	fn(ctxt: ref Draw->Context, argv: list of string);
};

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	sys->print("termtest: inicio (file2chan + sh -c)\n");
	if(sys->bind("#s", "/mnt", Sys->MBEFORE) < 0){
		sys->print("termtest: bind #s /mnt: %r\n");
		return;
	}
	fio := sys->file2chan("/mnt", "out");
	if(fio == nil){
		sys->print("termtest: file2chan: %r\n");
		return;
	}

	cmds := array[] of {
		"echo oi",
		"cat /dev/time",
		"ls /dis",
		"echo oi | wc",
		"echo oi | cat",
		"date",
		"nosuchcmd",
	};
	for(i := 0; i < len cmds; i++)
		run(fio, cmds[i]);

	sys->print("termtest: fim\n");
}

run(fio: ref Sys->FileIO, cmd: string)
{
	line := "{" + cmd + "} < /dev/null > /mnt/out >[2] /mnt/out";
	out := "";
	done := chan of int;
	spawn termexec(line, done);
	serving := 1;
	while(serving){
		alt {
		(off, d, fid, rc) := <-fio.write =>
			if(rc != nil){
				if(d != nil)
					out += string d[0:];
				rc <-= (len d, nil);
			}
		(off, cnt, fid, rc) := <-fio.read =>
			if(rc != nil)
				rc <-= (array[0] of byte, nil);
		<-done =>
			serving = 0;
		}
	}
	if(out == "")
		out = "(sem saida)";
	sys->print("termtest: [%s] ->\n%s\n", cmd, out);
}

termexec(line: string, done: chan of int)
{
	sh := load Sh Sh->PATH;
	if(sh == nil){
		sys->print("termtest: load %s: %r\n", Sh->PATH);
		done <-= 1;
		return;
	}
	err := "";
	{
		s := sh->system(nil, line);
		if(s != nil)
			err = s;
	} exception e {
	"fail:*" =>
		err = e;
	}
	if(err != "")
		sys->print("termtest: sh erro: %s\n", err);
	done <-= 1;
}
