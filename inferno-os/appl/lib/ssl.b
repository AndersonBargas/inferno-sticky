implement SSL;

include "sys.m";
	sys: Sys;

include "keyring.m";
	kr: Keyring;
include "security.m";

sslclone(): (ref Sys->Connection, string)
{
	if(sys == nil)
		sys = load Sys Sys->PATH;
	(rc, nil) := sys->stat("#D");	# only the local device will work, because local file descriptors are used
	if(rc < 0)
		return (nil, sys->sprint("cannot access SSL device #D: %r"));
	c := ref Sys->Connection;
	c.dir = "#D";
	if(rc >= 0){
		(rc, nil) = sys->stat("#D/ssl");	# another variant
		if(rc >= 0)
			c.dir = "#D/ssl";
	}
	clonef := c.dir+"/clone";
	c.cfd = sys->open(clonef, Sys->ORDWR);
	if(c.cfd == nil)
		return (nil, sys->sprint("cannot open %s: %r", clonef));
	s := readstring(c.cfd);
	if(s == nil)
		return (nil, sys->sprint("cannot read %s: %r", clonef));
	c.dir += "/" + s;
	return (c, nil);
}

connect(fd: ref Sys->FD): (string, ref Sys->Connection)
{
	(c, err) := sslclone();
	if(c == nil)
		return (err, nil);
	c.dfd = sys->open(c.dir + "/data", Sys->ORDWR);
	if(c.dfd == nil)
		return (sys->sprint("cannot open data: %r"), nil);
	if(sys->fprint(c.cfd, "fd %d", fd.fd) < 0)
		return (sys->sprint("cannot push fd: %r"), nil);
	return (nil, c);
}

secret(c: ref Sys->Connection, secretin, secretout: array of byte): string
{
	if(sys == nil)
		sys = load Sys Sys->PATH;

	if(secretin != nil){
		fd := sys->open(c.dir + "/secretin", Sys->ORDWR);
		if(fd == nil)
			return sys->sprint("cannot open %s: %r", c.dir + "/secretin");
		if(sys->write(fd, secretin, len secretin) < 0)
			return sys->sprint("cannot write %s: %r", c.dir + "/secretin");
	}

	if(secretout != nil){
		fd := sys->open(c.dir + "/secretout", Sys->ORDWR);
		if(fd == nil)
			return sys->sprint("cannot open %s: %r", c.dir + "/secretout");
		if(sys->write(fd, secretout, len secretout) < 0)
			return sys->sprint("cannot open %s: %r", c.dir + "/secretout");
	}
	return nil;
}

#
# ssl(3) refuses the same secret both ways under aes_256_gcm (it would
# give both directions one key and one run of nonces), so a secret the
# two ends share is made into one for each way: HMAC-SHA-384 keyed by
# it, of a label naming the way.  The client sends under the first and
# the server under the second.  The labels and the order are
# InferNode's, so a Sticky and an InferNode host agree.
#
secrets(shared: array of byte, client: int): (array of byte, array of byte)
{
	c2s := hmacsha384(array of byte "infernode ssl client to server", shared);
	s2c := hmacsha384(array of byte "infernode ssl server to client", shared);
	if(client)
		return (s2c, c2s);
	return (c2s, s2c);
}

# RFC 2104 over Keyring's sha384 (block 128 bytes)
hmacsha384(data, key: array of byte): array of byte
{
	if(kr == nil)
		kr = load Keyring Keyring->PATH;
	B: con 128;
	if(len key > B){
		k := array[Keyring->SHA384dlen] of byte;
		kr->sha384(key, len key, k, nil);
		key = k;
	}
	ipad := array[B] of {* => byte 16r36};
	opad := array[B] of {* => byte 16r5c};
	for(i := 0; i < len key; i++){
		ipad[i] ^= key[i];
		opad[i] ^= key[i];
	}
	inner := array[Keyring->SHA384dlen] of byte;
	st := kr->sha384(ipad, B, nil, nil);
	kr->sha384(data, len data, inner, st);
	out := array[Keyring->SHA384dlen] of byte;
	st = kr->sha384(opad, B, nil, nil);
	kr->sha384(inner, len inner, out, st);
	return out;
}

algs(): (list of string, list of string)
{
	(c, nil) := sslclone();
	if(c == nil)
		return (nil, nil);
	c.dfd = nil;
	(nil, encalgs) := sys->tokenize(readstring(sys->open(c.dir+"/encalgs", Sys->OREAD)), " \t\n");
	(nil, hashalgs) := sys->tokenize(readstring(sys->open(c.dir+"/hashalgs", Sys->OREAD)), " \t\n");
	return (encalgs, hashalgs);
}

readstring(fd: ref Sys->FD): string
{
	if(fd == nil)
		return nil;
	buf := array[256] of byte;
	n := sys->read(fd, buf, len buf);
	if(n < 0)
		return nil;
	return string buf[0:n];
}
