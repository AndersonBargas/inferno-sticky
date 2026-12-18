implement Mic;

#
# mic -- record from /dev/mic (16 kHz, 16-bit little-endian, mono PCM)
#
#	mic [-s secs] [-g gain] [-w] > file	raw PCM (or WAV with -w)
#	mic -l [-s secs] [-g gain]		level per second: rms and peak
#
# Integer arithmetic only: the level is the RMS and the peak of the
# samples, 0..32767, plus a bar.
#

include "sys.m";
	sys: Sys;

include "draw.m";

Mic: module
{
	init:	fn(ctxt: ref Draw->Context, args: list of string);
};

Rate:	con 16000;
Bps:	con 2*Rate;

stderr:	ref Sys->FD;

usage()
{
	sys->fprint(stderr, "usage: mic [-l] [-w] [-s secs] [-g gain]\n");
	raise "fail:usage";
}

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	stderr = sys->fildes(2);

	level := 0;
	wav := 0;
	secs := 3;
	gain := 0;
	for(argv = tl argv; argv != nil; argv = tl argv){
		a := hd argv;
		case a {
		"-l" =>
			level = 1;
		"-w" =>
			wav = 1;
		"-s" =>
			argv = tl argv;
			if(argv == nil)
				usage();
			secs = int hd argv;
		"-g" =>
			argv = tl argv;
			if(argv == nil)
				usage();
			gain = int hd argv;
		* =>
			usage();
		}
	}
	if(secs <= 0)
		usage();

	if(gain > 0){
		ctl := sys->open("/dev/micctl", Sys->OWRITE);
		if(ctl == nil || sys->fprint(ctl, "gain %d", gain) < 0){
			sys->fprint(stderr, "mic: gain: %r\n");
			raise "fail:gain";
		}
	}

	fd := sys->open("/dev/mic", Sys->OREAD);
	if(fd == nil){
		sys->fprint(stderr, "mic: /dev/mic: %r\n");
		raise "fail:open";
	}

	out := sys->fildes(1);
	if(wav && !level)
		sys->write(out, wavhdr(secs*Bps), 44);

	buf := array[Bps] of byte;
	for(s := 0; s < secs; s++){
		n := readn(fd, buf, Bps);
		if(n < 0){
			sys->fprint(stderr, "mic: read: %r\n");
			raise "fail:read";
		}
		if(level)
			sys->print("%d: %s\n", s+1, stats(buf, n));
		else if(sys->write(out, buf, n) != n){
			sys->fprint(stderr, "mic: write: %r\n");
			raise "fail:write";
		}
	}
}

readn(fd: ref Sys->FD, buf: array of byte, n: int): int
{
	t := 0;
	while(t < n){
		m := sys->read(fd, buf[t:], n-t);
		if(m < 0)
			return -1;
		if(m == 0)
			break;
		t += m;
	}
	return t;
}

stats(buf: array of byte, n: int): string
{
	sum := big 0;
	peak := 0;
	ns := n/2;
	for(i := 0; i < ns; i++){
		v := int buf[2*i] | (int buf[2*i+1] << 8);
		if(v >= 16r8000)
			v -= 16r10000;
		if(v < 0)
			v = -v;
		if(v > peak)
			peak = v;
		sum += big (v*v);
	}
	rms := 0;
	if(ns > 0)
		rms = isqrt(sum / big ns);
	bar := "";
	for(k := 0; k < 40 && k*32768/40 < peak; k++)
		bar += "#";
	return sys->sprint("rms %5d peak %5d %s", rms, peak, bar);
}

isqrt(x: big): int
{
	r := big 0;
	b := big 1 << 30;
	while(b > x)
		b >>= 2;
	while(b != big 0){
		if(x >= r + b){
			x -= r + b;
			r = (r >> 1) + b;
		}else
			r >>= 1;
		b >>= 2;
	}
	return int r;
}

wavhdr(n: int): array of byte
{
	h := array[44] of byte;
	h[0:] = array of byte "RIFF";
	put32(h, 4, 36+n);
	h[8:] = array of byte "WAVEfmt ";
	put32(h, 16, 16);
	put16(h, 20, 1);		# PCM
	put16(h, 22, 1);		# mono
	put32(h, 24, Rate);
	put32(h, 28, Bps);
	put16(h, 32, 2);		# block align
	put16(h, 34, 16);		# bits
	h[36:] = array of byte "data";
	put32(h, 40, n);
	return h;
}

put16(h: array of byte, o: int, v: int)
{
	h[o] = byte v;
	h[o+1] = byte (v>>8);
}

put32(h: array of byte, o: int, v: int)
{
	put16(h, o, v);
	put16(h, o+2, v>>16);
}
