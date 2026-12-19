#
# MPEG-1/2/2.5 Layer III (MP3) decoder, fixed point (appl/lib/mp3).
#
#	mp3 := load Mp3 Mp3->PATH;
#	mp3->init();
#	d := Decoder.new();
#	(used, nsamp, nch, hz) := d.decode(buf[0:n], pcm);
#
# decode looks for the next frame in buf and decodes it into pcm as
# 16-bit little-endian samples, channels interleaved (nch of them:
# 1 for a mono stream or when d.mono is set); pcm must hold
# Mp3->MAXPCM bytes.  used is how many bytes of buf it consumed (garbage
# and tags skipped included); nsamp is the number of samples per channel
# it wrote, 0 when buf holds no whole frame yet (keep the unused bytes,
# read more and call again) or when the frame only filled the bit
# reservoir.  At the end of the stream a buf with no frame gives used>0
# and nsamp==0 until it is used up.
#
Mp3: module
{
	PATH:	con "/dis/lib/mp3.dis";

	MAXPCM:	con 1152*2*2;	# one frame, stereo, 16 bits
	MAXFRAME: con 2304+4;	# the largest frame; keep at least this much in buf

	Gr: adt {
		sfb:		array of int;
		part23, bigvalues, sfcompress: int;
		globalgain, blocktype, mixed, nlongsfb, nshortsfb: int;
		tablesel, regioncount, subblockgain: array of int;
		preflag, sfscale, count1table, scfsi: int;
	};

	Decoder: adt {
		hdr:		array of byte;
		freebytes:	int;
		reserv:		int;
		reservbuf:	array of byte;
		overlap:	array of int;	# 2 x 288
		qmf:		array of int;	# 15 x 64
		# scratch, kept to avoid garbage
		maindata:	array of byte;
		bs:		array of byte;
		bspos, bslimit:	int;
		gr:		array of ref Gr;
		grbuf:		array of int;	# 2 x 576
		scf:		array of int;
		syn:		array of int;
		istpos:		array of int;	# 2 x 39
		scfm, scfs:	array of int;	# per band: mantissa, shift
		mono:		int;	# set to 1 to get one channel (L+R)/2: half the synthesis cost

		new:		fn(): ref Decoder;
		decode:		fn(d: self ref Decoder, mp3: array of byte, pcm: array of byte): (int, int, int, int);
	};

	init:	fn();
	id3len:	fn(b: array of byte): int;	# size of an ID3v2 tag at b[0], or 0
};
