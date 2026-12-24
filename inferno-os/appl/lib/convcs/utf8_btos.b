implement Btos;

include "sys.m";
include "convcs.m";

sys : Sys;

init(nil : string) : string
{
	sys = load Sys Sys->PATH;
	return nil;
}

btos(nil : Convcs->State, b : array of byte, n : int) : (Convcs->State, string, int)
{
	nbytes := 0;
	str := "";

	if (n == -1) {
		# gather as much as possible
		nbytes = sys->utfbytes(b, len b);
		if (nbytes > 0)
			str = string b[:nbytes];
	} else {
		# want bytes hold at most want characters: convert them at once
		while (nbytes < len b && len str < n) {
			want := n - len str;
			if (want > len b - nbytes)
				want = len b - nbytes;
			run := b[nbytes:nbytes+want];
			m := sys->utfbytes(run, want);
			if (m <= 0) {
				# a character cut by want, or by the end of b
				(ch, l, nil) := sys->byte2char(b, nbytes);
				if (l <= 0)
					break;
				str[len str] = ch;
				nbytes += l;
				continue;
			}
			# all of run, not run[:m]: both calls must stop at the
			# same place, and a bad sequence at the end depends on it
			str += string run;
			nbytes += m;
		}
	}
	return (nil, str, nbytes);
}
