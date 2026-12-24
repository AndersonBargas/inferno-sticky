/*
 * FS gravavel do Inferno no Sticky: RAM (#R) e flash (#P) -- round 78.
 *
 * Dois devices com a MESMA arvore de nos em RAM, um volatil e um
 * persistente:
 *
 *   #R  ramfs  -- arvore so' na RAM.  O boot monta em /tmp (kbind no
 *       main.c): e' o que o shell precisa para `echo > /tmp/x', para os
 *       pipes (`{cmd}'), para notas rapidas e para compilar sem tocar no
 *       rootfs (que e' read-only).  Perde tudo no reboot.
 *
 *   #P  datafs -- a mesma arvore, mas cada mutacao (create/write/remove)
 *       e' anexada como um registro num LOG na particao `data' do flash
 *       (flashwr.c).  No boot o log e' relido e a arvore reconstruida:
 *       os arquivos sobrevivem ao reboot.  O boot monta em /data.
 *
 * Por que log e nao "superblock + inodes": o flash NOR so' apaga setores
 * de 4 KB e so' programa 0->1; um FS que reescreve metadados no lugar
 * precisa de erase antes de cada escrita.  O log-append e' o que o
 * proprio logfs do Inferno faz: escreve sempre no fim, nunca no lugar; o
 * replay no boot reconstroi o estado.
 *
 * Formato do registro (64 bytes de cabecalho + payload, tudo LE):
 *
 *   0  magic 'RLOG'          4  versao (1) + op (1) + reservado (2)
 *   8  id do no' (4)        12  id do pai (4)
 *  16  perm/tipo (4)        20  offset no arquivo (4)
 *  24  tamanho do payload (4)
 *  28  soma (4) -- s = s*31 + byte, sobre 0..27 + 32..59 + payload
 *  32  nome (28 bytes, NUL-padded)
 *  60  reservado (4)
 *
 * O no' tem um `id' persistente (0 = raiz) porque o indice na tabela de
 * RAM muda de um boot para o outro.  Cada setor de 4 KB so' guarda
 * registros inteiros (payload maximo 3 KB): o replay para no primeiro
 * registro invalido e o append nunca poe um registro em cima de outro --
 * se nao cabe no setor corrente, pula para o proximo.
 *
 * Limites: arquivo de 256 KB no /data e 1 MB no /tmp, 128 nos, 1 MB de
 * dados por FS, log de 1,94 MB.  Uma escrita maior que um registro
 * (3 KB) vira varios registros seguidos (rwrite).
 *
 * Power loss (issue #143).  What is on the flash at any instant must
 * replay to a state the user has seen:
 *
 *   - A record cut in the middle fails its sum and is dropped.
 *   - A file rewritten in place (create over it, then write) is a GROUP:
 *     the truncate and the records of the first write carry a mark in
 *     byte 6, and the replay applies all of them or none.  Until the new
 *     contents are whole in the log the file keeps the old ones, which
 *     also stay in RAM (Rnode.old*).  An older kernel ignores byte 6.
 *   - `echo compact > /data/ctl' writes the live tree to the END of the
 *     partition and reads it back before it erases anything, then moves it
 *     to the start.  The last sector says how far that got, and the boot
 *     finishes or undoes it (compactresume).
 *   - The log never grows into the room that copy needs (logroom): it is
 *     "full" while it can still be compacted.
 *   - The sector after the one being written is always blank, so the
 *     replay cannot run on into records of an older log.
 */
#include "u.h"
#include "../port/lib.h"
#include "mem.h"
#include "dat.h"
#include "fns.h"
#include "../port/error.h"

enum {
	Maxnodes	= 128,		/* nos (arquivos + diretorios) */
	Maxfile		= 256*1024,	/* per file on #P (/data) */
	Maxtotal	= 1024*1024,	/* soma dos dados na RAM */
	Maxtmpfile	= Maxtotal,	/* per file on #R (/tmp): only the RAM limits it */

	Rechdr		= 64,		/* cabecalho do registro do log */
	Recmagic	= 0x524c4f47,	/* 'RLOG' */
	Recver		= 1,
	Recmaxpay	= 3072,		/* cabe um registro por setor de 4 KB */
	Sectorsize	= 4096,

	Logcreate	= 'c',
	Logwrite	= 'w',
	Logremove	= 'r',
	Logtrunc	= 't',	/* length do arquivo = offset (OTRUNC, wstat) */
	Logrename	= 'n',	/* the name of a file or directory, in its place (wstat) */

	/* byte 6 of a record: its place in a group (0: not in one) */
	Gnone		= 0,
	Gbegin,		/* the truncate that opens the group */
	Gmid,
	Gend,		/* the group holds from here on */

	/*
	 * Compaction: the last sector of the partition holds up to three
	 * marks, one per page, programmed as the work advances.
	 */
	Cmagic		= 0x434d5031,	/* 'CMP1' */
	Cmarksize	= 16,		/* magic, stage, sectors, ~sectors */
	Cstart		= 0,	/* the copy is being written: undo */
	Ccopied,		/* the copy is whole, the log is going: redo */
	Cmoved,			/* the log is in place, the copy is going */

	/*
	 * A sector of a compacted log carries at least this much of what
	 * livebytes() counts: it holds at most 3 record headers over that
	 * count and leaves less than a header and a word unused.
	 */
	Packed		= Sectorsize - 3*Rechdr - Rechdr - 8,
	Nodecost	= 2*Rechdr + 4,	/* create, first write, padding */
};

typedef struct Rnode Rnode;
typedef struct Rfs Rfs;

struct Rnode {
	int	used;
	int	parent;		/* indice do pai; -1 na raiz */
	ulong	gen;		/* geracao do slot (entra no qid) */
	ulong	id;		/* id persistente (0 = raiz) */
	char	name[KNAMELEN];
	int	isdir;
	ulong	perm;
	vlong	length;
	uchar	*data;
	ulong	cap;
	/*
	 * Opened with OTRUNC and not written yet: length is 0 and this is
	 * what the file still has on the flash.
	 */
	int	pend;
	uchar	*old;
	ulong	oldlen;
	ulong	oldcap;
};

struct Rfs {
	QLock;
	Rnode	node[Maxnodes];
	ulong	gen;		/* contador de geracao */
	ulong	nextid;		/* proximo id persistente */
	ulong	nbytes;		/* soma de length dos arquivos */
	ulong	oldbytes;	/* sum of oldlen */
	int	persist;	/* 1 = #P (log na flash) */
	int	readonly;	/* sem particao/DATARO/erro da flash: so' leitura */
	int	full;		/* "log full" already printed */
	ulong	logn;		/* registros aplicados no replay */
	ulong	logsect;	/* setor corrente do append */
	ulong	logused;	/* bytes usados no setor corrente */
};

static Rfs	ramfs;
static Rfs	datafs;

/* id do no' /data/ctl (0 = ainda nao existe) */
static ulong	ctlid;

static long	rread(Chan*, void*, long, vlong);
static long	rwrite(Chan*, void*, long, vlong);
static void	rcreate(Chan*, char*, int, ulong);
static void	rremove(Chan*);
static void	mkdefaults(Rfs*);
static void	settrunc(Rfs*, Rnode*, ulong);
static void	wapply(Rfs*, Rnode*, ulong, uchar*, ulong);
static char	Elog[] = "flash log full or failing (see /data/ctl)";
static char	Ero[] = "read-only (the flash failed, or an image without writes)";

/* ------------------------------------------------------------------ */
/* utilidades                                                          */

static ulong
le32(uchar *p)
{
	return (ulong)p[0] | (ulong)p[1]<<8 | (ulong)p[2]<<16 | (ulong)p[3]<<24;
}

static void
put32(uchar *p, ulong v)
{
	p[0] = v;
	p[1] = v>>8;
	p[2] = v>>16;
	p[3] = v>>24;
}

/* s = s*31 + byte -- a mesma soma do mkroot.py; pega escrita parcial */
static ulong
sum31(ulong s, uchar *p, ulong n)
{
	ulong i;

	if(p == nil)
		return s;
	for(i = 0; i < n; i++)
		s = s*31 + p[i];
	return s;
}

/*
 * Qual dos dois FS e' o chan.  NAO da' para olhar devtab[c->type]->dc: o
 * devwalk/devstat chamam o gen num CLONE cujo `type' e' 0 de proposito
 * ("device doesn't know about this channel yet", dev.c) -- foi o bug do
 * primeiro `cat /tmp/x' do round 78: o gen do clone caia no datafs e nao
 * achava o arquivo criado no ramfs.  O `aux' (posto no attach) e' copiado
 * pelo devclone e identifica a instancia.
 */
static Rfs*
fsfor(Chan *c)
{
	return c->aux != nil ? (Rfs*)c->aux : &ramfs;
}

static vlong
nodepath(Rnode *n, int idx)
{
	return (vlong)n->gen << 16 | (idx + 1);
}

static int
nodeindex(Rfs *fs, Rnode *n)
{
	return n - fs->node;
}

/*
 * No' a partir do qid.path.  path 0 e' a raiz; os demais levam o indice
 * do slot e a geracao (slot reaproveitado tem geracao nova, entao um
 * chan velho nao "vira" o no' novo).
 */
static Rnode*
pathnode(Rfs *fs, vlong path)
{
	int idx;
	Rnode *n;

	if(path == 0)
		return &fs->node[0];
	idx = (int)(path & 0xffff) - 1;
	if(idx < 0 || idx >= Maxnodes)
		return nil;
	n = &fs->node[idx];
	if(!n->used || n->gen != (ulong)(path >> 16))
		return nil;
	return n;
}

static Rnode*
idnode(Rfs *fs, ulong id)
{
	int i;

	for(i = 0; i < Maxnodes; i++)
		if(fs->node[i].used && fs->node[i].id == id)
			return &fs->node[i];
	return nil;
}

static Rnode*
findchild(Rfs *fs, Rnode *dir, char *name)
{
	int i, p;
	Rnode *n;

	p = nodeindex(fs, dir);
	for(i = 0; i < Maxnodes; i++){
		n = &fs->node[i];
		if(n->used && n->parent == p && strcmp(n->name, name) == 0)
			return n;
	}
	return nil;
}

static int
havenchild(Rfs *fs, Rnode *dir)
{
	int i, p;

	p = nodeindex(fs, dir);
	for(i = 0; i < Maxnodes; i++)
		if(fs->node[i].used && fs->node[i].parent == p)
			return 1;
	return 0;
}

static int
countnodes(Rfs *fs)
{
	int i, n;

	for(i = n = 0; i < Maxnodes; i++)
		if(fs->node[i].used)
			n++;
	return n;
}

/*
 * Cria o no' (ja' validado o nome e a unicidade).  `id' 0 = pega o
 * proximo id persistente; o replay passa o id que veio do log.
 */
static Rnode*
newnode(Rfs *fs, Rnode *dir, char *name, int isdir, ulong perm, ulong id)
{
	int i;
	Rnode *n;

	if(strlen(name) == 0 || strlen(name) >= KNAMELEN)
		error("invalid name");
	if(strchr(name, '/') != nil)
		error("name has a /");
	if(findchild(fs, dir, name) != nil)
		error(Eexist);

	for(i = 0; i < Maxnodes; i++)
		if(!fs->node[i].used)
			break;
	if(i == Maxnodes)
		error("no free nodes");

	n = &fs->node[i];
	memset(n, 0, sizeof *n);
	n->used = 1;
	n->parent = nodeindex(fs, dir);
	n->gen = ++fs->gen;
	n->id = id ? id : ++fs->nextid;
	if(n->id > fs->nextid)
		fs->nextid = n->id;
	n->isdir = isdir;
	n->perm = perm & 0777;
	if(isdir)
		n->perm |= DMDIR;
	strncpy(n->name, name, KNAMELEN-1);
	return n;
}

static void
freenode(Rfs *fs, Rnode *n)
{
	if(n->data != nil){
		fs->nbytes -= n->length;
		free(n->data);
	}
	if(n->pend){
		fs->oldbytes -= n->oldlen;
		free(n->old);
	}
	if(n->id == ctlid)
		ctlid = 0;
	memset(n, 0, sizeof *n);
}

static ulong
maxfile(Rfs *fs)
{
	return fs->persist ? Maxfile : Maxtmpfile;
}

/* reserva espaco no buffer do arquivo (cresce em dobro, teto maxfile) */
static void
grow(Rfs *fs, Rnode *n, ulong want)
{
	uchar *p;
	ulong cap;

	if(want <= n->cap)
		return;
	cap = n->cap ? n->cap : 256;
	while(cap < want)
		cap *= 2;
	if(cap > maxfile(fs))
		cap = maxfile(fs);
	if(want > cap)
		error("file too large");
	p = realloc(n->data, cap);
	if(p == nil)
		error("out of memory");
	memset(p + n->cap, 0, cap - n->cap);
	n->data = p;
	n->cap = cap;
}

/* ------------------------------------------------------------------ */
/* log da flash (#P)                                                   */

/*
 * The commands without the one-byte markers of flashwrprog() and its
 * like: a check or a compaction is thousands of them.
 */
static int
rdflash(ulong off, void *p, ulong n)
{
	return flashrgnread(flashwrbase, flashwrlen, off, p, n);
}

static int
erasesect(ulong sect)
{
	return flashrgnerase(flashwrbase, flashwrlen, sect, Sectorsize);
}

/* 1 = [off, off+n) is erased, 0 = it is not, -1 = cannot read */
static int
isblank(ulong off, ulong n)
{
	uchar b[240];
	ulong i, m;

	for(; n > 0; off += m, n -= m){
		m = n < sizeof b ? n : sizeof b;
		if(rdflash(off, b, m) != 0)
			return -1;
		for(i = 0; i < m; i++)
			if(b[i] != 0xff)
				return 0;
	}
	return 1;
}

/* erase the sector unless it already is; 0 = it is blank now */
static int
mkblank(ulong sect)
{
	int i;

	for(i = 0; i < 3; i++){
		if(isblank(sect, Sectorsize) == 1)
			return 0;
		if(erasesect(sect) != 0)
			return -1;
	}
	return isblank(sect, Sectorsize) == 1 ? 0 : -1;
}

/* program and read back: 0 = the bytes are in the flash */
static int
progcheck(ulong off, uchar *p, ulong n)
{
	uchar b[240];
	ulong i, m;
	int try;

	if(flashrgnprog(flashwrbase, flashwrlen, off, p, n) != 0)
		return -1;
	for(i = 0; i < n; i += m){
		m = n - i < sizeof b ? n - i : sizeof b;
		for(try = 0;; try++){
			if(rdflash(off + i, b, m) == 0 && memcmp(b, p + i, m) == 0)
				break;
			if(try == 2)
				return -1;
		}
	}
	return 0;
}

static ulong
logpos(Rfs *fs)
{
	return fs->logsect + fs->logused;
}

/* what the live tree costs in a compacted log, headers included */
static ulong
livebytes(Rfs *fs)
{
	return fs->nbytes + fs->oldbytes + countnodes(fs)*Nodecost;
}

/*
 * Where the log must stop for a tree of `live' bytes to be compacted: the
 * end of the partition holds the marks, the copy, and before it a blank
 * sector that ends the replay of the log.
 */
static ulong
logroom(ulong live)
{
	ulong keep;

	keep = (live/Packed + 1 + 2) * Sectorsize;
	return keep < flashwrlen ? flashwrlen - keep : 0;
}

/* build a record in rec (Rechdr + Recmaxpay bytes); returns its size */
static ulong
mkrec(uchar *rec, int group, int op, ulong id, ulong parent, ulong perm,
	ulong off, char *name, void *payload, ulong len)
{
	ulong sum;

	memset(rec, 0, Rechdr);
	put32(rec+0, Recmagic);
	rec[4] = Recver;
	rec[5] = op;
	rec[6] = group;
	rec[7] = group>>8;
	put32(rec+8, id);
	put32(rec+12, parent);
	put32(rec+16, perm);
	put32(rec+20, off);
	put32(rec+24, len);
	if(name != nil)
		strncpy((char*)rec+32, name, KNAMELEN-1);
	if(len > 0)
		memmove(rec+Rechdr, payload, len);
	memset(rec+Rechdr+len, 0, -len & 3);

	/* soma sobre 0..27 + nome (32..59) + payload */
	sum = sum31(0, rec, 28);
	sum = sum31(sum, rec+32, 28);
	sum = sum31(sum, rec+Rechdr, len);
	put32(rec+28, sum);
	return (Rechdr + len + 3) & ~3UL;
}

/* how much the live tree grows with a record */
static long
recgrow(Rfs *fs, int group, int op, ulong id, ulong off, ulong len)
{
	Rnode *n;

	if(op == Logcreate)
		return Nodecost;
	n = idnode(fs, id);
	if(n == nil || (group & 0xff) == Gbegin)
		return 0;
	switch(op){
	case Logwrite:
		return off + len > n->length ? off + len - n->length : 0;
	case Logtrunc:
		return (long)off - (long)(n->length + n->oldlen);
	case Logremove:
		return -(long)(n->length + n->oldlen + Nodecost);
	}
	return 0;
}

/*
 * Append a record to the log.  Returns 0, or -1: log full (nothing was
 * written and a smaller log may still take it), no partition, or a flash
 * that does not keep what is written (the FS turns read-only: the next
 * boot tells what is there).  `group' is Gnone, or Gbegin... with the
 * number of the record in its group from bit 8 up (byte 7), so that the
 * replay sees one missing.  Called with the fs locked.
 */
static int
logrec(Rfs *fs, int group, int op, ulong id, ulong parent, ulong perm,
	ulong off, char *name, void *payload, ulong len)
{
	uchar rec[Rechdr + Recmaxpay];
	ulong size, sect, used, room, live;
	long more;
	int try;

	if(!fs->persist || !flashwrok || fs->readonly)
		return -1;
	if(len > Recmaxpay)
		return -1;
	live = livebytes(fs);
	more = recgrow(fs, group & 0xff, op, id, off, len);
	room = logroom(live + more);
	/*
	 * A log already past its room (filled by an older kernel) cannot be
	 * compacted until something is removed: let that through.
	 */
	if(more < 0 && fs->logsect + Sectorsize > logroom(live))
		room = flashwrlen;
	size = mkrec(rec, group, op, id, parent, perm, off, name, payload, len);

	for(try = 0; try < 3; try++){
		/* registro inteiro dentro de um setor */
		sect = fs->logsect;
		used = fs->logused;
		if(used + size > Sectorsize){
			sect += Sectorsize;
			used = 0;
		}
		if(sect + Sectorsize > room){
			if(!fs->full)
				print("datafs: log full; `echo compact > /data/ctl'\n");
			fs->full = 1;
			return -1;
		}
		/*
		 * A new sector.  It and the next one are blank unless a power
		 * loss left them half written or half erased, so this normally
		 * erases nothing (an erase stops the system for 50 ms).
		 */
		if(used == 0){
			if(sect + 2*Sectorsize <= flashwrlen &&
			   mkblank(sect + Sectorsize) != 0)
				break;
			if(mkblank(sect) != 0)
				break;
		}
		if(progcheck(sect + used, rec, size) == 0){
			fs->logsect = sect;
			fs->logused = used + size;
			return 0;
		}
		print("datafs: bad write at 0x%lux\n", sect + used);
		/*
		 * The replay leaves a sector at its first bad record, and the
		 * log at a sector that begins with one: go to the next sector,
		 * or erase this one.
		 */
		if(used != 0){
			fs->logsect = sect;
			fs->logused = Sectorsize;
		}else if(erasesect(sect) != 0)
			break;
	}
	fs->readonly = 1;
	print("datafs: flash write failed (log at 0x%lux)\n", logpos(fs));
	return -1;
}

static int
logappend(Rfs *fs, int op, ulong id, ulong parent, ulong perm, ulong off,
	char *name, void *payload, ulong len)
{
	return logrec(fs, Gnone, op, id, parent, perm, off, name, payload, len);
}

/*
 * Muda o `length' de um arquivo na RAM: corta (OTRUNC, wstat) ou estende
 * com zeros.  Chamado com o fs travado.
 */
static void
settrunc(Rfs *fs, Rnode *n, ulong len)
{
	if(len < n->length){
		fs->nbytes -= n->length - len;
		n->length = len;
		return;
	}
	if(len > n->length){
		if(fs->nbytes + (len - n->length) > Maxtotal)
			error("no space (RAM)");
		grow(fs, n, len);
		memset(n->data + n->length, 0, len - n->length);
		fs->nbytes += len - n->length;
		n->length = len;
	}
}

/* set the contents aside: the file is empty in RAM, not in the log */
static void
setpend(Rfs *fs, Rnode *n)
{
	n->pend = 1;
	n->old = n->data;
	n->oldlen = n->length;
	n->oldcap = n->cap;
	n->data = nil;
	n->cap = 0;
	n->length = 0;
	fs->nbytes -= n->oldlen;
	fs->oldbytes += n->oldlen;
}

/*
 * The file was opened with OTRUNC: it is empty in RAM, and the log hears
 * of it with the first write, in one group with it, or at the close.  A
 * power loss in between leaves the old contents, not an empty file.
 */
static void
opentrunc(Rfs *fs, Rnode *n)
{
	if(n->isdir)
		error(Eisdir);
	if(!fs->persist){
		settrunc(fs, n, 0);
		return;
	}
	if(n->length == 0)
		return;		/* also when it is pending already */
	if(!flashwrok || fs->readonly)
		error(Ero);
	setpend(fs, n);
}

/* the new contents are in the log: forget the old ones */
static void
freeold(Rfs *fs, Rnode *n)
{
	fs->oldbytes -= n->oldlen;
	free(n->old);
	n->old = nil;
	n->oldlen = 0;
	n->oldcap = 0;
	n->pend = 0;
}

/* the new contents did not make it: back to the old ones */
static void
unpend(Rfs *fs, Rnode *n)
{
	fs->nbytes -= n->length;
	free(n->data);
	n->data = n->old;
	n->length = n->oldlen;
	n->cap = n->oldcap;
	fs->nbytes += n->length;
	n->old = nil;
	freeold(fs, n);
}

/* no write came: the file is just empty */
static void
endpend(Rfs *fs, Rnode *n)
{
	if(logappend(fs, Logtrunc, n->id, 0, 0, 0, nil, nil, 0) != 0){
		unpend(fs, n);
		error(fs->readonly ? Ero : Elog);
	}
	freeold(fs, n);
}

/*
 * Antes nao havia como encurtar um arquivo: o open com OTRUNC era
 * ignorado e o log so' fazia o `length' crescer, entao `echo x > f' por
 * cima de um f maior deixava o rabo antigo (o /data/wifi ficou com a
 * senha errada assim).  Agora o truncate e' um registro proprio
 * (Logtrunc), escrito antes de mudar a RAM.
 */
static void
rtrunc(Rfs *fs, Rnode *n, ulong len)
{
	if(n->isdir)
		error(Eisdir);
	if(len > maxfile(fs))
		error("file too large");
	if(len == n->length)
		return;
	if(n->pend)
		endpend(fs, n);
	if(len > n->length && fs->nbytes + (len - n->length) > Maxtotal)
		error("no space (RAM)");
	if(fs->persist && logappend(fs, Logtrunc, n->id, 0, 0, len, nil, nil, 0) != 0)
		error(fs->readonly ? Ero : Elog);
	settrunc(fs, n, len);
}

/* the file whose group the replay is in; nil = none */
typedef struct Rgroup Rgroup;
struct Rgroup
{
	Rnode	*n;
	int	seq;
};

static void
groupdrop(Rfs *fs, Rgroup *g)
{
	if(g->n != nil && g->n->pend)
		unpend(fs, g->n);
	g->n = nil;
}

/*
 * Read the record at off.  Returns its size, 0 if there is no whole
 * record there, -1 if the flash cannot be read.  A bad sum is read again:
 * the wrong bit may be in the transfer, not in the chip.
 */
static int
getrec(ulong off, uchar *rec)
{
	ulong left, len, sum;
	int try;

	left = Sectorsize - off%Sectorsize;
	if(left < Rechdr)
		return 0;
	for(try = 0; try < 3; try++){
		if(rdflash(off, rec, Rechdr) != 0)
			return -1;
		if(le32(rec) == 0xffffffff)
			return 0;
		len = le32(rec+24);
		if(le32(rec) != Recmagic || rec[4] != Recver ||
		   len > Recmaxpay || len > left - Rechdr)
			continue;
		if(rdflash(off + Rechdr, rec+Rechdr, len) != 0)
			return -1;
		sum = sum31(0, rec, 28);
		sum = sum31(sum, rec+32, 28);
		sum = sum31(sum, rec+Rechdr, len);
		if(sum == le32(rec+28))
			return (Rechdr + len + 3) & ~3UL;
	}
	return 0;
}

/* apply one record to the tree; may error() */
static void
applyrec(Rfs *fs, Rgroup *g, uchar *rec)
{
	ulong id, parent, perm, off, len;
	char *name;
	Rnode *dir, *n;

	id = le32(rec+8);
	parent = le32(rec+12);
	perm = le32(rec+16);
	off = le32(rec+20);
	len = le32(rec+24);
	name = (char*)rec+32;
	name[KNAMELEN-1] = 0;
	n = idnode(fs, id);

	if(rec[6] == Gmid || rec[6] == Gend){
		/* a repeated record (a retried write) is the same bytes again */
		if(g->n == nil)
			return;
		if(g->n != n || (rec[7] != (g->seq & 0xff) &&
		   rec[7] != (g->seq+1 & 0xff))){
			groupdrop(fs, g);
			return;
		}
		g->seq = rec[7];
	}else
		groupdrop(fs, g);	/* cut by a power loss, or refused */

	switch(rec[5]){
	case Logcreate:
		dir = idnode(fs, parent);
		if(dir == nil || !dir->isdir || n != nil)
			break;
		/* same name again: the record that removed it was damaged */
		n = findchild(fs, dir, name);
		if(n != nil && !havenchild(fs, n))
			freenode(fs, n);
		n = newnode(fs, dir, name, (perm & DMDIR) != 0, perm & 0777, id);
		if(parent == 0 && strcmp(name, "ctl") == 0)
			ctlid = n->id;
		break;
	case Logwrite:
		if(n == nil || n->isdir || off > Maxfile || off + len > Maxfile)
			break;
		if(off + len > n->length &&
		   fs->nbytes + (off + len - n->length) > Maxtotal)
			break;
		grow(fs, n, off + len);
		wapply(fs, n, off, rec+Rechdr, len);
		break;
	case Logtrunc:
		if(n == nil || n->isdir || off > Maxfile)
			break;
		if(rec[6] == Gbegin){
			setpend(fs, n);
			g->n = n;
			g->seq = rec[7];
		}else
			settrunc(fs, n, off);
		break;
	case Logremove:
		if(n != nil && n->parent >= 0)
			freenode(fs, n);
		break;
	case Logrename:
		if(n == nil || n->parent < 0 || name[0] == 0)
			break;
		dir = findchild(fs, &fs->node[n->parent], name);
		if(dir == n)
			break;
		if(dir != nil){		/* as in Logcreate */
			if(havenchild(fs, dir))
				break;
			freenode(fs, dir);
		}
		strcpy(n->name, name);
		break;
	}
	if(rec[6] == Gend){
		freeold(fs, n);
		g->n = nil;
	}
}

/*
 * Replay: read the records from the start and rebuild the tree.  The log
 * ends at a sector that does not begin with a whole record.  If that
 * sector is not blank and there are records after it, it is a damaged
 * sector in the middle of the log: only its records are lost.
 */
static void
logreplay(Rfs *fs)
{
	uchar rec[Rechdr + Recmaxpay];
	ulong sect, used, s, nbad, nskip;
	int size;
	Rgroup g;

	/* a arvore comeca com so' a raiz */
	memset(fs->node, 0, sizeof fs->node);
	fs->node[0].used = 1;
	fs->node[0].parent = -1;
	fs->node[0].isdir = 1;
	fs->node[0].perm = DMDIR | 0777;
	fs->node[0].gen = 0;
	fs->node[0].id = 0;
	strcpy(fs->node[0].name, "/");
	fs->gen = 0;
	fs->nextid = 0;
	fs->nbytes = 0;
	fs->oldbytes = 0;
	fs->logn = 0;
	fs->logsect = 0;
	fs->logused = 0;
	ctlid = 0;

	g.n = nil;
	nbad = nskip = 0;
	size = 0;
	for(sect = 0; sect + Sectorsize <= flashwrlen; sect += Sectorsize){
		for(used = 0; (size = getrec(sect + used, rec)) > 0; used += size){
			if(!waserror()){
				applyrec(fs, &g, rec);
				poperror();
			}else
				nskip++;
			fs->logn++;
		}
		if(size < 0)
			break;
		if(used == 0){
			for(s = sect; s + Sectorsize <= flashwrlen; s += Sectorsize)
				if((size = getrec(s, rec)) != 0 || le32(rec) == 0xffffffff)
					break;
			if(size < 0)
				break;
			if(size == 0)
				break;
			nbad += (s - sect)/Sectorsize;
			sect = s - Sectorsize;
			continue;
		}
		fs->logsect = sect;
		fs->logused = used;
	}
	groupdrop(fs, &g);
	if(size < 0){
		/* writing now could go over records that were not seen */
		fs->readonly = 1;
		print("datafs: cannot read the log at 0x%lux\n", sect);
	}
	if(nbad != 0 || nskip != 0)
		print("datafs: replay: %lud damaged sectors, %lud records that do not apply\n",
			nbad, nskip);
	/*
	 * The append goes on in the last sector with records if the rest of
	 * it is blank.  If it is not (a power loss in the middle of a
	 * record) nothing is written over it: on to the next sector.
	 */
	if(fs->logused != 0 && isblank(logpos(fs), Sectorsize - fs->logused) != 1)
		fs->logused = Sectorsize;
	print("datafs: replay: %lud records, %d nodes, %lud data bytes; append at 0x%lux+%lud\n",
		fs->logn, countnodes(fs), fs->nbytes, fs->logsect, fs->logused);
}

/* ------------------------------------------------------------------ */
/* compaction                                                          */

/* put a record of the compacted log at base+pos; returns the new pos, 0 = failed */
static ulong
putnode(ulong base, ulong pos, int dry, int op, Rnode *n, ulong parent, ulong off,
	void *payload, ulong len)
{
	uchar rec[Rechdr + Recmaxpay];
	ulong size;

	size = (Rechdr + len + 3) & ~3UL;
	if(pos%Sectorsize + size > Sectorsize)
		pos += Sectorsize - pos%Sectorsize;
	if(!dry){
		if(op == Logcreate)
			mkrec(rec, Gnone, op, n->id, parent, n->perm, 0, n->name, nil, 0);
		else
			mkrec(rec, Gnone, op, n->id, 0, 0, off, nil, payload, len);
		if(progcheck(base + pos, rec, size) != 0)
			return 0;
	}
	return pos + size;
}

/*
 * Write the live tree as a log at base (blank sectors), parents before
 * their children, every sector filled up.  Returns the bytes used, 0 if
 * the flash fails.  A dry run only counts.
 */
static ulong
writetree(Rfs *fs, ulong base, int dry)
{
	uchar order[Maxnodes], *data;
	ulong pos, off, chunk, left, length;
	int i, j, no;
	Rnode *n;

	no = 0;
	order[no++] = 0;
	for(i = 0; i < no; i++)
		for(j = 1; j < Maxnodes; j++)
			if(fs->node[j].used && fs->node[j].parent == order[i])
				order[no++] = j;

	pos = 0;
	for(i = 1; i < no; i++){
		n = &fs->node[order[i]];
		pos = putnode(base, pos, dry, Logcreate, n, fs->node[n->parent].id, 0, nil, 0);
		if(pos == 0)
			return 0;
		data = n->pend ? n->old : n->data;
		length = n->pend ? n->oldlen : n->length;
		for(off = 0; off < length; off += chunk){
			left = Sectorsize - pos%Sectorsize;
			if(left < Rechdr + 4)
				left = Sectorsize;
			chunk = left - Rechdr;
			if(chunk > Recmaxpay)
				chunk = Recmaxpay;
			if(chunk > length - off)
				chunk = length - off;
			pos = putnode(base, pos, dry, Logwrite, n, 0, off, data + off, chunk);
			if(pos == 0)
				return 0;
		}
	}
	return pos;
}

static ulong
marksect(void)
{
	return flashwrlen - Sectorsize;
}

static void
mkmark(uchar *b, int stage, ulong nsect)
{
	put32(b, Cmagic);
	put32(b+4, stage);
	put32(b+8, nsect);
	put32(b+12, ~nsect);
}

static int
setmark(int stage, ulong nsect)
{
	uchar b[Cmarksize];

	mkmark(b, stage, nsect);
	return progcheck(marksect() + stage*256, b, sizeof b);
}

/*
 * Take the marks away.  An erase cut in the middle leaves any mixture of
 * bits, and an old stage read back alone would redo work whose source is
 * gone: so they are first overwritten with zeros, the last stage last.
 */
static int
clearmarks(void)
{
	static int order[] = { Ccopied, Cstart, Cmoved };
	uchar b[Cmarksize];
	int i;

	memset(b, 0, sizeof b);
	for(i = 0; i < nelem(order); i++)
		if(progcheck(marksect() + order[i]*256, b, sizeof b) != 0)
			return -1;
	return mkblank(marksect());
}

/* the last stage reached and the sectors of the copy; -1 = no compaction */
static int
getmark(ulong *nsect)
{
	uchar b[Cmarksize], w[Cmarksize];
	int stage, try;

	for(stage = Cmoved; stage >= Cstart; stage--)
		for(try = 0; try < 3; try++){
			if(rdflash(marksect() + stage*256, b, sizeof b) != 0)
				continue;
			*nsect = le32(b+8);
			mkmark(w, stage, *nsect);
			if(memcmp(b, w, sizeof b) == 0 && *nsect > 0 &&
			   *nsect < flashwrlen/Sectorsize/2)
				return stage;
		}
	return -1;
}

static int
blankrange(ulong a, ulong end)
{
	for(; a < end; a += Sectorsize)
		if(mkblank(a) != 0)
			return -1;
	return 0;
}

static int
copysect(ulong to, ulong from)
{
	uchar b[240];
	ulong i, m;
	int try;

	for(try = 0; try < 3; try++){
		if(mkblank(to) != 0)
			return -1;
		for(i = 0; i < Sectorsize; i += m){
			m = Sectorsize - i < sizeof b ? Sectorsize - i : sizeof b;
			if(rdflash(from + i, b, m) != 0 || progcheck(to + i, b, m) != 0)
				break;
		}
		if(i >= Sectorsize)
			return 0;
	}
	return -1;
}

/*
 * From the given stage to the end.  Every step can be done again from its
 * beginning, which is what the boot does after a power loss.
 */
static int
compactfrom(int stage, ulong nsect)
{
	ulong copy, i;

	copy = marksect() - nsect*Sectorsize;
	if(stage == Ccopied){
		for(i = 0; i < nsect*Sectorsize; i += Sectorsize)
			if(copysect(i, copy + i) != 0)
				return -1;
		if(blankrange(i, copy) != 0 || setmark(Cmoved, nsect) != 0)
			return -1;
	}
	if(blankrange(copy, marksect()) != 0)
		return -1;
	return clearmarks();
}

/* boot, before the replay: finish or undo a compaction cut by a power loss */
static void
compactresume(Rfs *fs)
{
	ulong nsect;
	int stage;

	stage = getmark(&nsect);
	if(stage < 0)
		return;
	print("datafs: compact: interrupted, %s (%lud sectors)\n",
		stage == Cstart ? "undoing" : "finishing", nsect);
	if(compactfrom(stage, nsect) != 0){
		fs->readonly = 1;
		print("datafs: compact: flash failed; trying again at the next boot\n");
	}
}

/*
 * `echo compact > /data/ctl': rewrite the log with only the live tree.
 * Never at boot and never by itself: it takes some 50 ms per sector of the
 * log, with the FS locked.
 *
 * There is no room for the copy in a log that an older kernel filled to
 * the end.  `compact force' then does what that kernel did: erase, and
 * write the tree from RAM; a power loss in the middle loses files.
 */
static int
datacompact(int force)
{
	Rfs *fs;
	ulong s, size, nsect, end, copy;
	int r;

	fs = &datafs;
	if(!fs->persist || !flashwrok){
		print("datafs: compact: partition unavailable\n");
		return -1;
	}
	if(fs->readonly){
		print("datafs: compact: /data is read-only\n");
		return -1;
	}
	qlock(&fs->QLock);
	if(waserror()){
		qunlock(&fs->QLock);
		nexterror();
	}
	r = -1;
	size = writetree(fs, 0, 1);
	nsect = (size + Sectorsize - 1)/Sectorsize;
	end = fs->logsect;
	if(fs->logused != 0)
		end += Sectorsize;
	print("datafs: compact: %lud sectors to %lud\n", end/Sectorsize, nsect);
	if(nsect*Sectorsize >= end){
		print("datafs: compact: nothing to reclaim\n");
		r = 0;
		goto out;
	}
	if(end + (nsect+2)*Sectorsize <= flashwrlen){
		copy = marksect() - nsect*Sectorsize;
		if(mkblank(marksect()) != 0 || setmark(Cstart, nsect) != 0 ||
		   blankrange(end, marksect()) != 0 || writetree(fs, copy, 0) == 0){
			/* the log was not touched */
			print("datafs: compact: flash write failed; the log stays as it was\n");
			compactfrom(Cstart, nsect);
			goto out;
		}
		if(setmark(Ccopied, nsect) != 0 || compactfrom(Ccopied, nsect) != 0){
			fs->readonly = 1;
			print("datafs: compact: flash failed; the next boot goes on\n");
			goto out;
		}
	}else if(!force){
		print("datafs: compact: no room for a safe copy: remove %lud KB of files, or `echo compact force > /data/ctl' (a power loss while it runs loses files)\n",
			(end + (nsect+2)*Sectorsize - flashwrlen)/1024);
		goto out;
	}else{
		/* from the end down: cut in the middle, the start still replays */
		for(s = flashwrlen; s > 0; s -= Sectorsize)
			if(mkblank(s - Sectorsize) != 0)
				break;
		if(s > 0 || writetree(fs, 0, 0) == 0){
			fs->readonly = 1;
			print("datafs: compact: flash failed at 0x%lux\n", s);
			goto out;
		}
	}
	fs->logsect = (nsect - 1)*Sectorsize;
	fs->logused = size - fs->logsect;
	fs->full = 0;
	r = 0;
	print("datafs: compact: ok (%lud KB, %d nodes)\n", size/1024, countnodes(fs));
out:
	poperror();
	qunlock(&fs->QLock);
	return r;
}

/* ------------------------------------------------------------------ */
/* gen/walk/stat/open (comuns aos dois devices)                        */

static int
rgen(Chan *c, char *name, Dirtab*, int, int s, Dir *dp)
{
	Rfs *fs;
	Rnode *n, *d;
	Qid q;
	int i, cnt, r;

	fs = fsfor(c);
	qlock(&fs->QLock);
	if(waserror()){
		qunlock(&fs->QLock);
		nexterror();
	}

	n = pathnode(fs, c->qid.path);
	if(n == nil){
		poperror();
		qunlock(&fs->QLock);
		return -1;
	}

	r = -1;
	if(s == DEVDOTDOT){
		if(n->parent < 0){
			mkqid(&q, 0, 0, QTDIR);
			devdir(c, q, "/", 0, eve, DMDIR|0777, dp);
		} else {
			d = &fs->node[n->parent];
			mkqid(&q, nodepath(d, n->parent), 0, QTDIR);
			devdir(c, q, d->name, 0, eve, d->perm, dp);
		}
		r = 1;
		goto out;
	}

	if(!n->isdir){
		/* arquivo: s=0 devolve ele mesmo (devstat depende disso) */
		if(s != 0)
			goto out;
		mkqid(&q, nodepath(n, nodeindex(fs, n)), 0, QTFILE);
		devdir(c, q, n->name, n->length, eve, n->perm, dp);
		r = 1;
		goto out;
	}

	/* diretorio: procura por nome ou enumera os filhos */
	cnt = 0;
	for(i = 0; i < Maxnodes; i++){
		d = &fs->node[i];
		if(!d->used || d->parent != nodeindex(fs, n))
			continue;
		if(name != nil && strcmp(name, d->name) != 0)
			continue;
		if(name == nil && cnt != s){
			cnt++;
			continue;
		}
		mkqid(&q, nodepath(d, i), 0, d->isdir ? QTDIR : QTFILE);
		devdir(c, q, d->name, d->isdir ? 0 : d->length, eve, d->perm, dp);
		r = 1;
		goto out;
	}
	/*
	 * Nome procurado e nao achado: -1 (fim).  Devolver 0 aqui faz o
	 * devwalk chamar o gen de novo com o mesmo nome para sempre -- foi
	 * o travamento do primeiro `echo oi > /tmp/x` do round 78.
	 */
out:
	poperror();
	qunlock(&fs->QLock);
	return r;
}

static Walkqid*
rwalk(Chan *c, Chan *nc, char **name, int nname)
{
	return devwalk(c, nc, name, nname, 0, 0, rgen);
}

static int
rstat(Chan *c, uchar *db, int n)
{
	return devstat(c, db, n, 0, 0, rgen);
}

static Chan*
ropen(Chan *c, int omode)
{
	Rfs *fs;
	Rnode *n;

	c = devopen(c, omode, 0, 0, rgen);
	if((omode & OTRUNC) && !(c->qid.type & QTDIR)){
		fs = fsfor(c);
		qlock(&fs->QLock);
		if(waserror()){
			qunlock(&fs->QLock);
			c->flag &= ~COPEN;
			nexterror();
		}
		n = pathnode(fs, c->qid.path);
		if(n == nil)
			error(Enonexist);
		/* /data/ctl recebe comandos: nao ha' o que truncar */
		if(!(fs->persist && ctlid != 0 && n->id == ctlid))
			opentrunc(fs, n);
		poperror();
		qunlock(&fs->QLock);
	}
	return c;
}

static void
rrename(Rfs *fs, Rnode *n, char *name)
{
	if(n->parent < 0 || fs->persist && ctlid != 0 && n->id == ctlid)
		error(Eperm);
	if(strlen(name) >= KNAMELEN || strchr(name, '/') != nil ||
	   strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
		error("invalid name");
	if(findchild(fs, &fs->node[n->parent], name) != nil)
		error(Eexist);
	if(fs->persist && logappend(fs, Logrename, n->id, 0, 0, 0, name, nil, 0) != 0)
		error(fs->readonly ? Ero : Elog);
	strcpy(n->name, name);
}

/*
 * wstat: the length (truncate) and the name.  A rename is one record, so a
 * power loss leaves the old name or the new one, whatever is under it.
 */
static int
rwstat(Chan *c, uchar *db, int n)
{
	Rfs *fs;
	Rnode *node;
	Dir d;
	char strs[128];

	if(convM2D(db, n, &d, strs) == 0)
		error(Eshortstat);
	fs = fsfor(c);
	qlock(&fs->QLock);
	if(waserror()){
		qunlock(&fs->QLock);
		nexterror();
	}
	node = pathnode(fs, c->qid.path);
	if(node == nil)
		error(Enonexist);
	if(d.mode != ~0UL && (d.mode & 0777) != (node->perm & 0777))
		error(Eperm);
	if(d.name[0] != 0 && strcmp(d.name, node->name) != 0)
		rrename(fs, node, d.name);
	if(d.length != ~0LL){
		if(d.length < 0 || d.length > maxfile(fs))
			error("file too large");
		rtrunc(fs, node, d.length);
	}
	poperror();
	qunlock(&fs->QLock);
	return n;
}

/*
 * A file opened with OTRUNC and closed without a write is empty: only now
 * does the log say so.
 */
static void
rclose(Chan *c)
{
	Rfs *fs;
	Rnode *n;

	fs = fsfor(c);
	if(!fs->persist || !(c->flag & COPEN) || (c->qid.type & QTDIR) ||
	   c->mode == OREAD)
		return;
	qlock(&fs->QLock);
	if(!waserror()){
		n = pathnode(fs, c->qid.path);
		if(n != nil && n->pend)
			endpend(fs, n);
		poperror();
	}
	qunlock(&fs->QLock);
}

/* ------------------------------------------------------------------ */
/* /data/ctl                                                           */

static long
ctlread(Rfs *fs, void *va, long n, vlong off)
{
	char buf[256];
	int len;

	len = snprint(buf, sizeof buf,
		"datafs %s: %lud KB of %lud, %lud records, %lud bytes, %d nodes\n",
		fs->readonly ? "read-only" : "writable",
		logpos(fs)/1024, flashwrlen/1024, fs->logn, fs->nbytes,
		countnodes(fs));
	if(off >= len)
		return 0;
	if(off + n > len)
		n = len - off;
	memmove(va, buf + off, n);
	return n;
}

static long
ctlwrite(Rfs *fs, void *va, long n)
{
	char buf[64];

	if(n >= (long)sizeof buf)
		n = sizeof buf - 1;
	memmove(buf, va, n);
	buf[n] = 0;
	if(strncmp(buf, "compact", 7) == 0){
		if(datacompact(strstr(buf, "force") != nil) < 0)
			error("datafs: not compacted (see the console)");
		return n;
	}
	if(strncmp(buf, "status", 6) == 0){
		print("datafs: %lud KB of %lud, %lud records, %d nodes, %lud bytes, %s\n",
			logpos(fs)/1024, flashwrlen/1024, fs->logn,
			countnodes(fs), fs->nbytes,
			fs->readonly ? "read-only" : "writable");
		return n;
	}
	if(strncmp(buf, "sync", 4) == 0)
		return n;
	error("datafs ctl: use compact, compact force, status or sync");
	return 0;
}

/* ------------------------------------------------------------------ */
/* read/write/create/remove                                            */

static long
rread(Chan *c, void *va, long n, vlong off)
{
	Rfs *fs;
	Rnode *node;

	fs = fsfor(c);
	if(c->qid.type & QTDIR)
		return devdirread(c, (char*)va, n, 0, 0, rgen);

	qlock(&fs->QLock);
	if(waserror()){
		qunlock(&fs->QLock);
		nexterror();
	}
	node = pathnode(fs, c->qid.path);
	if(node == nil)
		error(Enonexist);
	if(node->isdir)
		error(Eisdir);
	if(fs->persist && ctlid != 0 && node->id == ctlid){
		poperror();
		qunlock(&fs->QLock);
		return ctlread(fs, va, n, off);
	}
	if(off >= node->length){
		poperror();
		qunlock(&fs->QLock);
		return 0;
	}
	if(off + n > node->length)
		n = node->length - off;
	memmove(va, node->data + off, n);
	poperror();
	qunlock(&fs->QLock);
	return n;
}

/* copy a piece into the RAM image (the buffer is already grown) */
static void
wapply(Rfs *fs, Rnode *node, ulong off, uchar *p, ulong n)
{
	if(off > node->length){
		memset(node->data + node->length, 0, off - node->length);
		fs->nbytes += off - node->length;
		node->length = off;
	}
	memmove(node->data + off, p, n);
	if(off + n > node->length){
		fs->nbytes += off + n - node->length;
		node->length = off + n;
	}
}

static long
rwrite(Chan *c, void *va, long n, vlong off)
{
	Rfs *fs;
	Rnode *node;
	ulong grown, done, chunk;
	int group, g, seq;

	fs = fsfor(c);
	qlock(&fs->QLock);
	if(waserror()){
		qunlock(&fs->QLock);
		nexterror();
	}
	node = pathnode(fs, c->qid.path);
	if(node == nil)
		error(Enonexist);
	if(node->isdir)
		error(Eisdir);
	if(off < 0 || off > maxfile(fs) || n < 0 || off + n > maxfile(fs))
		error("file too large");
	if(fs->persist && ctlid != 0 && node->id == ctlid){
		poperror();
		qunlock(&fs->QLock);
		return ctlwrite(fs, va, n);
	}

	grown = 0;
	if(off + n > node->length)
		grown = off + n - node->length;
	if(fs->nbytes + grown > Maxtotal)
		error("no space (RAM)");

	/* RAM primeiro (pode falhar sem sujar o log), depois o log */
	grow(fs, node, off + n);
	if(fs->persist){
		/*
		 * A log record holds at most Recmaxpay bytes: a larger write
		 * goes out as one record per piece, each applied to the RAM
		 * copy as soon as it is in the log, so RAM and log agree at
		 * every step.  A log that fills in the middle gives a short
		 * write (what is in the log stays); the first record failing
		 * is an error.  Before this, any write over 3 KB to /data
		 * failed whole (`mic -w > /data/...' kept only the header).
		 */
		done = 0;
		group = node->pend;
		seq = 0;
		if(group && n > 0 && logrec(fs, Gbegin, Logtrunc, node->id, 0,
		    0, 0, nil, nil, 0) != 0){
			unpend(fs, node);
			error(fs->readonly ? Ero : Elog);
		}
		while(done < n){
			chunk = n - done;
			if(chunk > Recmaxpay)
				chunk = Recmaxpay;
			g = Gnone;
			if(group)
				g = (done + chunk < n ? Gmid : Gend) | ++seq<<8;
			if(logrec(fs, g, Logwrite, node->id, 0, 0, off + done, nil,
			    (uchar*)va + done, chunk) != 0){
				if(group){
					/* the replay drops the group: so does the RAM */
					unpend(fs, node);
					done = 0;
				}
				if(done > 0)
					break;
				error(fs->readonly ? Ero : Elog);
			}
			wapply(fs, node, off + done, (uchar*)va + done, chunk);
			done += chunk;
		}
		if(group && n > 0)
			freeold(fs, node);
		n = done;
	}else
		wapply(fs, node, off, va, n);

	poperror();
	qunlock(&fs->QLock);
	return n;
}

/* ------------------------------------------------------------------ */
/*
 * Kernel-side append to a file of /data, for logs that must
 * survive a power loss (the battery log: with the battery dead and the
 * USB unplugged there is no console to read).  Creates the file on the
 * first call.  When the file would pass max bytes it is cut back to
 * zero and starts over, so the log never grows without bound.  Returns
 * 0, or -1 when /data is missing, read-only or full (the caller only
 * loses this line).  Each call costs one log record (Rechdr + n bytes
 * of flash), so keep it to a few lines an hour, or batch them.
 *
 * The name is at the root ("batlog") or one directory down
 * ("streams/battery", devstreams.c); the directory is created too.
 */
int
datalog(char *name, char *s, int n, ulong max)
{
	Rfs *fs;
	Rnode *root, *node;
	ulong id;
	char dname[KNAMELEN], *p;

	fs = &datafs;
	if(n <= 0 || n > Recmaxpay || max > Maxfile || !fs->node[0].used)
		return -1;
	qlock(&fs->QLock);
	if(waserror()){
		qunlock(&fs->QLock);
		return -1;
	}
	if(fs->readonly)
		error("readonly");
	root = &fs->node[0];
	if((p = strchr(name, '/')) != nil){
		if(p - name >= KNAMELEN)
			error("name");
		memmove(dname, name, p - name);
		dname[p - name] = 0;
		name = p + 1;
		node = findchild(fs, root, dname);
		if(node == nil){
			if(countnodes(fs) >= Maxnodes)
				error("nodes");
			id = fs->nextid + 1;
			if(logappend(fs, Logcreate, id, root->id, DMDIR|0777, 0, dname, nil, 0) != 0)
				error("log");
			node = newnode(fs, root, dname, 1, 0777, id);
		}
		if(!node->isdir)
			error(Enotdir);
		root = node;
	}
	node = findchild(fs, root, name);
	if(node == nil){
		if(countnodes(fs) >= Maxnodes)
			error("nodes");
		id = fs->nextid + 1;
		if(logappend(fs, Logcreate, id, root->id, 0666, 0, name, nil, 0) != 0)
			error("log");
		node = newnode(fs, root, name, 0, 0666, id);
	}
	if(node->isdir)
		error(Eisdir);
	if(node->pend)
		endpend(fs, node);
	if(node->length + n > max)
		rtrunc(fs, node, 0);
	if(fs->nbytes + n > Maxtotal)
		error("ram");
	grow(fs, node, node->length + n);
	if(logappend(fs, Logwrite, node->id, 0, 0, node->length, nil, (uchar*)s, n) != 0)
		error("log");
	wapply(fs, node, node->length, (uchar*)s, n);
	poperror();
	qunlock(&fs->QLock);
	return 0;
}

static void
rcreate(Chan *c, char *name, int omode, ulong perm)
{
	Rfs *fs;
	Rnode *dir, *n;
	int isdir;

	fs = fsfor(c);
	isdir = (perm & DMDIR) != 0;
	qlock(&fs->QLock);
	if(waserror()){
		qunlock(&fs->QLock);
		nexterror();
	}
	dir = pathnode(fs, c->qid.path);
	if(dir == nil)
		error(Enonexist);
	if(!dir->isdir)
		error(Enotdir);

	if(fs->persist){
		/* valida nome/espaco antes de mexer no log */
		if(strlen(name) == 0 || strlen(name) >= KNAMELEN ||
		   strchr(name, '/') != nil)
			error("invalid name");
		if(findchild(fs, dir, name) != nil)
			error(Eexist);
		if(countnodes(fs) >= Maxnodes)
			error("no free nodes");
		if(logappend(fs, Logcreate, fs->nextid + 1, dir->id,
		    perm & (DMDIR|0777), 0, name, nil, 0) != 0)
			error(fs->readonly ? Ero : Elog);
	}
	n = newnode(fs, dir, name, isdir, perm & 0777, 0);

	c->qid.path = nodepath(n, nodeindex(fs, n));
	c->qid.type = isdir ? QTDIR : QTFILE;
	c->mode = openmode(omode);
	c->flag |= COPEN;
	c->offset = 0;

	poperror();
	qunlock(&fs->QLock);
}

static void
rremove(Chan *c)
{
	Rfs *fs;
	Rnode *n;

	fs = fsfor(c);
	qlock(&fs->QLock);
	if(waserror()){
		qunlock(&fs->QLock);
		nexterror();
	}
	n = pathnode(fs, c->qid.path);
	if(n == nil)
		error(Enonexist);
	if(n->parent < 0)
		error(Eperm);
	if(n->isdir && havenchild(fs, n))
		error("directory not empty");
	if(fs->persist && logappend(fs, Logremove, n->id, 0, 0, 0, nil, nil, 0) != 0)
		error(fs->readonly ? Ero : Elog);
	freenode(fs, n);

	poperror();
	qunlock(&fs->QLock);
}

/* ------------------------------------------------------------------ */
/* dispositivos                                                        */

static Chan*
rattach(char *spec)
{
	Chan *c;

	c = devattach('R', spec);
	c->qid.path = 0;
	c->qid.type = QTDIR;
	c->aux = &ramfs;
	return c;
}

static Chan*
dattach(char *spec)
{
	Chan *c;

	c = devattach('P', spec);
	c->qid.path = 0;
	c->qid.type = QTDIR;
	c->aux = &datafs;
	return c;
}

Dev ramfsdevtab = {
	'R',
	"ramfs",

	devreset,
	devinit,
	devshutdown,
	rattach,
	rwalk,
	rstat,
	ropen,
	rcreate,
	rclose,
	rread,
	devbread,
	rwrite,
	devbwrite,
	rremove,
	rwstat,
};

Dev datafsdevtab = {
	'P',
	"datafs",

	devreset,
	devinit,
	devshutdown,
	dattach,
	rwalk,
	rstat,
	ropen,
	rcreate,
	rclose,
	rread,
	devbread,
	rwrite,
	devbwrite,
	rremove,
	rwstat,
};

/* ------------------------------------------------------------------ */
/* init do datafs (chamado no boot, depois do flashwrinit)             */

/*
 * Cria um no' E o registra no log (create).  Devolve o no' ou nil (log
 * cheio/erro).  Usado so' na montagem da arvore padrao.
 */
static Rnode*
mklog(Rfs *fs, Rnode *dir, char *name, int isdir)
{
	ulong id;
	Rnode *n;

	id = fs->nextid + 1;
	if(logappend(fs, Logcreate, id, dir->id, isdir ? DMDIR|0777 : 0666,
	    0, name, nil, 0) != 0)
		return nil;
	n = newnode(fs, dir, name, isdir, isdir ? 0777 : 0666, id);
	return n;
}

/*
 * Primeira vez (log vazio): so' o /data/ctl.  Configuracao (o
 * /data/lib/ndb/local, o /data/config) e' coisa do espaco de usuario:
 * o sysinit cria o que faltar.  Idempotente.
 */
static void
mkdefaults(Rfs *fs)
{
	Rnode *root, *n;

	root = &fs->node[0];
	if((n = findchild(fs, root, "ctl")) != nil)
		ctlid = n->id;
	else if((n = mklog(fs, root, "ctl", 0)) != nil)
		ctlid = n->id;
}

/*
 * Raiz do #R.  Precisa rodar antes do primeiro uso (o boot chama no
 * kdemoproc, antes do kbind em /tmp): sem isso o no' 0 fica zerado
 * (isdir=0) e o `create' num mount #R responde "not a directory".
 */
void
ramfsinit(void)
{
	Rfs *fs;

	fs = &ramfs;
	if(fs->node[0].used)
		return;
	memset(fs->node, 0, sizeof fs->node);
	fs->node[0].used = 1;
	fs->node[0].parent = -1;
	fs->node[0].isdir = 1;
	fs->node[0].perm = DMDIR | 0777;
	strcpy(fs->node[0].name, "/");
}

void
datafsinit(void)
{
	Rfs *fs;

	fs = &datafs;
	if(fs->persist)
		return;
	fs->persist = 1;

	/* raiz sempre existe, com ou sem flash */
	memset(fs->node, 0, sizeof fs->node);
	fs->node[0].used = 1;
	fs->node[0].parent = -1;
	fs->node[0].isdir = 1;
	fs->node[0].perm = DMDIR | 0777;
	strcpy(fs->node[0].name, "/");

	if(!flashwrok){
		fs->readonly = 1;
		print("datafs: no `data' partition -- /data has only its root (fw ok=%d base=0x%ux len=%lud)\n",
			flashwrok, flashwrbase, flashwrlen);
		return;
	}
#if !DATARO
	compactresume(fs);
#endif
	if(!fs->readonly)
		logreplay(fs);
	print("datafs: defaults...\n");
	mkdefaults(fs);
#if DATARO
	/*
	 * Imagem somente-leitura (round 84.2): a arvore padrao ja' vem
	 * pre-gravada na imagem do mkflash.sh; em runtime nenhum comando
	 * de escrita/erase da SPI1 e' emitido (o caminho seguro do PP/SE
	 * ainda nao esta' confirmado no silicio).
	 */
	fs->readonly = 1;
	print("datafs: /data READ-ONLY (image built without writes)\n");
#endif
	print("datafs: /data ready (%d nodes, %lud bytes)\n", countnodes(fs), fs->nbytes);
}
