implement Blesim;

#
# blesim - a pretend Bluetooth LE controller and peripheral, for testing
# blefs without a radio (QEMU, or a board with BLE off).
#
#	blesim [-f /chan/hcisim]
#	blefs -d /chan/hcisim
#
# It serves a file that behaves like #b/hci: each write is one H4 packet
# from the host, each read returns one H4 packet from the "controller".
# It answers the HCI commands blefs uses, advertises one device
# (12:34:56:78:9a:bc, "Sim-Sensor") while scanning, accepts a connection
# to it and serves a small GATT database over ATT:
#
#	1800 Generic Access	2a00 Device Name (read)
#	180f Battery		2a19 Battery Level (read, notify; drops 1% a second
#				while subscribed)
#	custom 128-bit		one characteristic (read, write): what was written
#

include "sys.m";
	sys: Sys;
include "draw.m";
include "arg.m";

Blesim: module {
	init: fn(nil: ref Draw->Context, argv: list of string);
};

HANDLE: con 16r40;
peer := array[] of {byte 16rbc, byte 16r9a, byte 16r78, byte 16r56, byte 16r34, byte 16r12};
local := array[] of {byte 16r01, byte 16r00, byte 16r5e, byte 16rd1, byte 16r57, byte 16re4};

outq: list of array of byte;	# oldest first
reads: list of (int, Sys->Rread);
scanning := 0;
connected := 0;
notifying := 0;
battery := 87;
custom: array of byte;
mtu := 23;

tick: chan of int;

init(nil: ref Draw->Context, argv: list of string)
{
	sys = load Sys Sys->PATH;
	custom = array of byte "hello from blesim";
	arg := load Arg Arg->PATH;
	path := "/chan/hcisim";
	arg->init(argv);
	arg->setusage("blesim [-f /chan/name]");
	while((o := arg->opt()) != 0)
		case o {
		'f' =>	path = arg->earg();
		* =>	arg->usage();
		}
	(dir, name) := splitpath(path);
	if(dir != "/chan")
		sys->bind("#s", dir, Sys->MBEFORE);
	fio := sys->file2chan(dir, name);
	if(fio == nil){
		sys->fprint(sys->fildes(2), "blesim: file2chan %s: %r\n", path);
		raise "fail:file2chan";
	}
	tick = chan of int;
	spawn ticker();
	spawn serve(fio);
}

splitpath(p: string): (string, string)
{
	for(i := len p - 1; i > 0; i--)
		if(p[i] == '/')
			return (p[0:i], p[i+1:]);
	return ("/chan", p);
}

ticker()
{
	for(;;){
		sys->sleep(500);
		tick <-= 1;
	}
}

serve(fio: ref Sys->FileIO)
{
	n := 0;
	for(;;) alt {
	(nil, count, nil, rc) := <-fio.read =>
		if(rc == nil)
			continue;
		reads = append2(reads, (count, rc));
		flush();
	(nil, data, nil, wc) := <-fio.write =>
		if(wc == nil)
			continue;
		wc <-= (len data, nil);
		host(data);
		flush();
	<-tick =>
		n++;
		if(scanning)
			advertise();
		if(connected && notifying && (n & 1) == 0){
			if(battery > 0)
				battery--;
			att(array[] of {byte 16r1b, byte 6, byte 0, byte battery});
		}
		flush();
	}
}

append2(l: list of (int, Sys->Rread), x: (int, Sys->Rread)): list of (int, Sys->Rread)
{
	if(l == nil)
		return x :: nil;
	return hd l :: append2(tl l, x);
}

send(b: array of byte)
{
	l: list of array of byte;
	for(q := outq; q != nil; q = tl q)
		l = hd q :: l;
	l = b :: l;
	outq = nil;
	for(; l != nil; l = tl l)
		outq = hd l :: outq;
}

flush()
{
	while(outq != nil && reads != nil){
		(count, rc) := hd reads;
		reads = tl reads;
		b := hd outq;
		outq = tl outq;
		if(len b > count)
			b = b[0:count];
		rc <-= (b, nil);
	}
}

event(code: int, p: array of byte)
{
	b := array[3 + len p] of byte;
	b[0] = byte 16r04;
	b[1] = byte code;
	b[2] = byte len p;
	b[3:] = p;
	send(b);
}

done(op: int, r: array of byte)
{
	p := array[3 + len r] of byte;
	p[0] = byte 1;
	p[1] = byte op;
	p[2] = byte (op >> 8);
	p[3:] = r;
	event(16r0e, p);
}

status(op, st: int)
{
	event(16r0f, array[] of {byte st, byte 1, byte op, byte (op >> 8)});
}

host(d: array of byte)
{
	if(len d < 1)
		return;
	case int d[0] {
	16r01 =>
		if(len d >= 4)
			command(int d[1] | (int d[2] << 8), d[4:]);
	16r02 =>
		if(len d >= 9){
			# one completed packet for the handle
			event(16r13, array[] of {byte 1, byte HANDLE, byte 0, byte 1, byte 0});
			l2 := d[5:];
			cid := int l2[2] | (int l2[3] << 8);
			if(cid == 4)
				attreq(l2[4:]);
		}
	}
}

command(op: int, p: array of byte)
{
	case op {
	16r1009 =>	# read BD_ADDR
		r := array[7] of byte;
		r[0] = byte 0;
		r[1:] = local;
		done(op, r);
	16r2002 =>	# LE read buffer size: 251 bytes x 4
		done(op, array[] of {byte 0, byte 251, byte 0, byte 4});
	16r200c =>	# LE set scan enable
		if(len p > 0)
			scanning = int p[0];
		done(op, array[] of {byte 0});
	16r200d =>	# LE create connection
		status(op, 0);
		if(len p >= 12 && eq(p[6:12], peer)){
			connected = 1;
			mtu = 23;
			e := array[19] of byte;
			e[0] = byte 16r01;	# subevent: connection complete
			e[1] = byte 0;
			e[2] = byte HANDLE;
			e[3] = byte 0;
			e[4] = byte 0;		# central
			e[5] = byte 0;		# public
			e[6:] = peer;
			e[12] = byte 16r28;
			e[13] = byte 0;
			e[14] = byte 0;
			e[15] = byte 0;
			e[16] = byte 16rf4;
			e[17] = byte 1;
			e[18] = byte 0;
			event(16r3e, e);
		}
		# any other address: the connection never completes, as in the air
	16r200e =>	# create connection cancel
		done(op, array[] of {byte 0});
		event(16r3e, array[] of {byte 16r01, byte 16r02, byte 0, byte 0, byte 0, byte 0,
			byte 0, byte 0, byte 0, byte 0, byte 0, byte 0, byte 0, byte 0, byte 0, byte 0,
			byte 0, byte 0, byte 0});
	16r0406 =>	# disconnect
		status(op, 0);
		if(connected){
			connected = 0;
			notifying = 0;
			event(16r05, array[] of {byte 0, byte HANDLE, byte 0, byte 16r16});
		}
	* =>
		done(op, array[] of {byte 0});
	}
}

eq(a, b: array of byte): int
{
	for(i := 0; i < len b; i++)
		if(a[i] != b[i])
			return 0;
	return 1;
}

advertise()
{
	name := array of byte "Sim-Sensor";
	ad := array[3 + 2 + len name] of byte;
	ad[0] = byte 2; ad[1] = byte 16r01; ad[2] = byte 16r06;	# flags
	ad[3] = byte (1 + len name); ad[4] = byte 16r09;		# complete name
	ad[5:] = name;
	e := array[1 + 1 + 1 + 1 + 6 + 1 + len ad + 1] of byte;
	e[0] = byte 16r02;	# advertising report
	e[1] = byte 1;
	e[2] = byte 0;		# ADV_IND
	e[3] = byte 0;		# public
	e[4:] = peer;
	e[10] = byte len ad;
	e[11:] = ad;
	e[11 + len ad] = byte (256 - 52);	# -52 dBm
	event(16r3e, e);
}

att(pdu: array of byte)
{
	b := array[9 + len pdu] of byte;
	b[0] = byte 16r02;
	b[1] = byte HANDLE;
	b[2] = byte 16r20;	# first fragment
	b[3] = byte (4 + len pdu);
	b[4] = byte 0;
	b[5] = byte len pdu;
	b[6] = byte 0;
	b[7] = byte 4;
	b[8] = byte 0;
	b[9:] = pdu;
	send(b);
}

atterr(op, h, e: int)
{
	att(array[] of {byte 16r01, byte op, byte h, byte (h >> 8), byte e});
}

# the database: (handle, type, value)
UUIDCUSTOMSVC := array[] of {byte 16rf0, byte 16rde, byte 16rbc, byte 16r9a, byte 16r78, byte 16r56,
	byte 16r34, byte 16r12, byte 16r34, byte 16r12, byte 16r78, byte 16r56,
	byte 16r01, byte 16r00, byte 16r5e, byte 16rd1};
UUIDCUSTOMCHR := array[] of {byte 16rf0, byte 16rde, byte 16rbc, byte 16r9a, byte 16r78, byte 16r56,
	byte 16r34, byte 16r12, byte 16r34, byte 16r12, byte 16r78, byte 16r56,
	byte 16r02, byte 16r00, byte 16r5e, byte 16rd1};

value(h: int): array of byte
{
	case h {
	3 =>	return array of byte "Sim-Sensor";
	6 =>	return array[] of {byte battery};
	7 =>	return array[] of {byte notifying, byte 0};
	10 =>	return custom;
	}
	return nil;
}

attreq(p: array of byte)
{
	if(len p < 1)
		return;
	op := int p[0];
	case op {
	16r02 =>	# MTU
		m := int p[1] | (int p[2] << 8);
		mtu = 185;
		if(m < mtu)
			mtu = m;
		att(array[] of {byte 16r03, byte 185, byte 0});
	16r10 =>	# read by group type: primary services
		s := int p[1] | (int p[2] << 8);
		if(s <= 1)
			att(array[] of {byte 16r11, byte 6, byte 1, byte 0, byte 3, byte 0, byte 0, byte 16r18,
				byte 4, byte 0, byte 7, byte 0, byte 16r0f, byte 16r18});
		else if(s <= 8){
			r := array[2 + 20] of byte;
			r[0] = byte 16r11; r[1] = byte 20;
			r[2] = byte 8; r[3] = byte 0; r[4] = byte 10; r[5] = byte 0;
			r[6:] = UUIDCUSTOMSVC;
			att(r);
		}else
			atterr(op, s, 16r0a);
	16r08 =>	# read by type: characteristic declarations
		s := int p[1] | (int p[2] << 8);
		e := int p[3] | (int p[4] << 8);
		if(s <= 2 && e >= 2)
			att(array[] of {byte 16r09, byte 7, byte 2, byte 0, byte 16r02, byte 3, byte 0, byte 0, byte 16r2a});
		else if(s <= 5 && e >= 5)
			att(array[] of {byte 16r09, byte 7, byte 5, byte 0, byte 16r12, byte 6, byte 0, byte 16r19, byte 16r2a});
		else if(s <= 9 && e >= 9){
			r := array[2 + 21] of byte;
			r[0] = byte 16r09; r[1] = byte 21;
			r[2] = byte 9; r[3] = byte 0; r[4] = byte 16r0a; r[5] = byte 10; r[6] = byte 0;
			r[7:] = UUIDCUSTOMCHR;
			att(r);
		}else
			atterr(op, s, 16r0a);
	16r04 =>	# find information
		s := int p[1] | (int p[2] << 8);
		e := int p[3] | (int p[4] << 8);
		if(s <= 7 && e >= 7)
			att(array[] of {byte 16r05, byte 1, byte 7, byte 0, byte 16r02, byte 16r29});
		else
			atterr(op, s, 16r0a);
	16r0a or 16r0c =>	# read, read blob
		h := int p[1] | (int p[2] << 8);
		off := 0;
		if(op == 16r0c)
			off = int p[3] | (int p[4] << 8);
		v := value(h);
		if(v == nil){
			atterr(op, h, 16r01);
			return;
		}
		if(off > len v){
			atterr(op, h, 16r07);
			return;
		}
		v = v[off:];
		if(len v > mtu - 1)
			v = v[0:mtu - 1];
		r := array[1 + len v] of byte;
		r[0] = byte (op + 1);
		r[1:] = v;
		att(r);
	16r12 =>	# write
		h := int p[1] | (int p[2] << 8);
		case h {
		7 =>
			notifying = int p[3] & 1;
			att(array[] of {byte 16r13});
		10 =>
			custom = array[len p - 3] of byte;
			custom[0:] = p[3:];
			att(array[] of {byte 16r13});
		* =>
			atterr(op, h, 16r03);
		}
	16r1e =>	# confirmation
		;
	* =>
		if((op & 16r40) == 0)
			atterr(op, 0, 16r06);
	}
}
