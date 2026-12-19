implement Play;

#
# The music app's player: MP3 -> Mp3 decoder -> 16-bit stereo PCM ->
# an Inferno audio file (audio(3)).  One track at a time, in its own
# process; the module functions steer it through a channel.
#
# The audio device takes only 8000, 11025, 22050 and 44100 Hz, so 48 and
# 32 kHz streams are resampled to 44100 (24 and 16 kHz to 22050, 12 kHz
# to 11025) by linear interpolation.  Mono streams, and stereo ones
# decoded as mono, are written as two equal channels so the device's
# format never changes in the middle of a track.
#
# The decoder is fixed point and costs most of the Sticky's CPU at
# 44.1 kHz stereo: while a track plays the CPU runs at 240 MHz (the
# previous speed comes back when playback stops), and if decoding still
# falls behind the player switches to mono (half the synthesis).
#

include "sys.m";
	sys: Sys;
include "mp3.m";
	mp3: Mp3;
	Decoder: import mp3;
include "play.m";

Cpause, Cresume, Cstop, Cmono, Cstereo: con iota;

ctl: chan of int;
pid := 0;
oldcpu := "";

init(): string
{
	sys = load Sys Sys->PATH;
	mp3 = load Mp3 Mp3->PATH;
	if(mp3 == nil)
		return sys->sprint("cannot load %s: %r", Mp3->PATH);
	mp3->init();
	return nil;
}

exists(p: string): int
{
	(ok, nil) := sys->stat(p);
	return ok >= 0;
}

sinks(): list of (string, string)
{
	l: list of (string, string);
	if(exists("/n/client/dev/audio"))
		l = ("/n/client/dev/audio", "computer") :: l;
	fd := sys->open("/n", Sys->OREAD);
	if(fd != nil){
		for(;;){
			(n, d) := sys->dirread(fd);
			if(n <= 0)
				break;
			for(i := 0; i < n; i++){
				name := d[i].name;
				p := "/n/" + name + "/dev/audio";
				if(name != "client" && exists(p))
					l = (p, name) :: l;
			}
		}
	}
	if(exists("/dev/audio"))
		l = ("/dev/audio", "this device") :: l;
	r: list of (string, string);
	for(; l != nil; l = tl l)
		r = hd l :: r;
	return r;
}

send(c: int)
{
	if(ctl == nil)
		return;
	alt{
	ctl <-= c =>
		;
	* =>
		;
	}
}

pause(on: int)
{
	if(on)
		send(Cpause);
	else
		send(Cresume);
}

setmono(on: int)
{
	if(on)
		send(Cmono);
	else
		send(Cstereo);
}

stop()
{
	if(pid != 0){
		fd := sys->open("#p/" + string pid + "/ctl", Sys->OWRITE);
		if(fd != nil)
			sys->fprint(fd, "kill");
		pid = 0;
	}
	ctl = nil;
	cpu(0);
}

start(file: string, sink: string, mono: int, ev: chan of string): string
{
	stop();
	fd := sys->open(file, Sys->OREAD);
	if(fd == nil)
		return sys->sprint("%s: %r", file);
	afd := sys->open(sink, Sys->OWRITE);
	if(afd == nil)
		return sys->sprint("%s: %r", sink);
	actl := sys->open(sink + "ctl", Sys->OWRITE);
	cpu(1);
	ctl = chan[8] of int;
	pidc := chan of int;
	spawn player(fd, afd, actl, mono, ctl, ev, pidc);
	pid = <-pidc;
	return nil;
}

# 240 MHz while playing; on=0 puts back what was there
cpu(on: int)
{
	fd := sys->open("/dev/power", Sys->ORDWR);
	if(fd == nil)
		return;
	if(on){
		if(oldcpu == ""){
			buf := array[512] of byte;
			n := sys->read(fd, buf, len buf);
			if(n > 0){
				s := string buf[0:n];
				for(i := 0; i + 4 < len s; i++)
					if(s[i:i+4] == "cpu="){
						j := i + 4;
						while(j < len s && s[j] >= '0' && s[j] <= '9')
							j++;
						oldcpu = s[i+4:j];
						break;
					}
			}
		}
		sys->fprint(fd, "cpu 240");
	}else if(oldcpu != ""){
		sys->fprint(fd, "cpu %s", oldcpu);
		oldcpu = "";
	}
}

devrate(hz: int): int
{
	case hz {
	48000 or 32000 =>
		return 44100;
	24000 or 16000 =>
		return 22050;
	12000 =>
		return 11025;
	}
	return hz;
}

# resampler state, carried from frame to frame
pos := 0;	# 16.16 position of the next output sample, from the frame's first input sample
prevl := 0;
prevr := 0;

sample(b: array of byte, i: int): int
{
	v := int b[2*i] | (int b[2*i+1] << 8);
	if(v & 16r8000)
		v -= 16r10000;
	return v;
}

# ns samples of nch channels at hz in pcm -> stereo at rate in out; bytes written
convert(pcm: array of byte, ns, nch, hz, rate: int, out: array of byte): int
{
	o := 0;
	if(hz == rate){
		if(nch == 2){
			out[0:] = pcm[0:4*ns];
			return 4*ns;
		}
		for(i := 0; i < ns; i++){
			out[o] = out[o+2] = pcm[2*i];
			out[o+1] = out[o+3] = pcm[2*i+1];
			o += 4;
		}
		return o;
	}
	step := (hz * 32768 / rate) * 2;	# hz<<16 would overflow
	last := (ns - 1) << 16;
	while(pos < last){
		i := pos >> 16;
		f := (pos & 16rffff) >> 1;
		l0, r0, l1, r1: int;
		if(i < 0){
			l0 = prevl;
			r0 = prevr;
		}else{
			l0 = sample(pcm, i*nch);
			r0 = sample(pcm, i*nch + nch - 1);
		}
		l1 = sample(pcm, (i+1)*nch);
		r1 = sample(pcm, (i+1)*nch + nch - 1);
		l := l0 + (((l1 - l0) * f) >> 15);
		r := r0 + (((r1 - r0) * f) >> 15);
		out[o] = byte l;
		out[o+1] = byte (l >> 8);
		out[o+2] = byte r;
		out[o+3] = byte (r >> 8);
		o += 4;
		pos += step;
	}
	pos -= ns << 16;
	prevl = sample(pcm, (ns-1)*nch);
	prevr = sample(pcm, (ns-1)*nch + nch - 1);
	return o;
}

player(fd, afd, actl: ref Sys->FD, mono: int, c: chan of int, ev: chan of string, pidc: chan of int)
{
	pidc <-= sys->pctl(0, nil);
	d := Decoder.new();
	d.mono = mono;
	buf := array[16384] of byte;
	pcm := array[Mp3->MAXPCM] of byte;
	out := array[2*Mp3->MAXPCM] of byte;
	n := 0;
	first := 1;
	eof := 0;
	paused := 0;
	srate := 0;
	rate := 0;
	written := 0;
	lastsec := -1;
	slow := 0;
	pos = 0;
	prevl = prevr = 0;
	for(;;){
		alt{
		x := <-c =>
			if(x == Cstop)
				return;
			(paused, d.mono) = cmd(x, paused, d.mono);
		* =>
			;
		}
		while(paused){
			x := <-c;
			if(x == Cstop)
				return;
			(paused, d.mono) = cmd(x, paused, d.mono);
		}

		if(!eof && n < len buf){
			m := sys->read(fd, buf[n:], len buf - n);
			if(m <= 0)
				eof = 1;
			else
				n += m;
		}
		if(first){
			first = 0;
			k := mp3->id3len(buf[0:n]);
			if(k > n){
				sys->seek(fd, big k, Sys->SEEKSTART);
				n = 0;
				continue;
			}
			if(k > 0){
				buf[0:] = buf[k:n];
				n -= k;
			}
		}
		if(n == 0)
			break;

		t0 := sys->millisec();
		(used, ns, nch, hz) := d.decode(buf[0:n], pcm);
		dt := sys->millisec() - t0;
		if(ns > 0){
			if(hz != srate){
				srate = hz;
				r := devrate(hz);
				if(r != rate){
					rate = r;
					if(actl != nil){
						sys->fprint(actl, "out rate %d", rate);
						sys->fprint(actl, "out chans 2");
						sys->fprint(actl, "out bits 16");
						sys->fprint(actl, "out enc pcm");
					}
				}
				pos = 0;
				prevl = prevr = 0;
			}
			m := convert(pcm, ns, nch, hz, rate, out);
			if(sys->write(afd, out, m) != m){
				ev <-= sys->sprint("err %r");
				return;
			}
			written += m / 4;
			# decoding over 85% of the frame's time, for two seconds: go mono
			if(!d.mono && dt*hz > ns*850){
				if(++slow > 2*hz/ns){
					d.mono = 1;
					ev <-= "mono";
				}
			}else
				slow = 0;
			sec := written / rate;
			if(sec != lastsec){
				lastsec = sec;
				alt{
				ev <-= "pos " + string sec =>
					;
				* =>
					;
				}
			}
		}
		if(used == 0 && (eof || n == len buf))
			break;
		buf[0:] = buf[used:n];
		n -= used;
	}
	ev <-= "done";
}

cmd(x, paused, mono: int): (int, int)
{
	case x {
	Cpause =>	paused = 1;
	Cresume =>	paused = 0;
	Cmono =>	mono = 1;
	Cstereo =>	mono = 0;
	}
	return (paused, mono);
}
