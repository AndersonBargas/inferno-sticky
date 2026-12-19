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
 * Quando o log enche (nao acontece sozinho em uso normal de config),
 * `echo compact > /data/ctl` reescreve tudo: apaga a particao inteira e
 * reemite a arvore viva (~25 s no silicio).  O boot NAO compacta sozinho.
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
};

struct Rfs {
	QLock;
	Rnode	node[Maxnodes];
	ulong	gen;		/* contador de geracao */
	ulong	nextid;		/* proximo id persistente */
	ulong	nbytes;		/* soma de length dos arquivos */
	int	persist;	/* 1 = #P (log na flash) */
	int	readonly;	/* log cheio/erro: so' leitura */
	ulong	logn;		/* registros aplicados no replay */
	ulong	logsect;	/* setor corrente do append */
	ulong	logused;	/* bytes usados no setor corrente */
	ulong	logbytes;	/* total escrito no log desde o boot */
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
		error("nome invalido");
	if(strchr(name, '/') != nil)
		error("nome com /");
	if(findchild(fs, dir, name) != nil)
		error(Eexist);

	for(i = 0; i < Maxnodes; i++)
		if(!fs->node[i].used)
			break;
	if(i == Maxnodes)
		error("sem nos livres");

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
		error("arquivo grande demais");
	p = realloc(n->data, cap);
	if(p == nil)
		error("sem memoria");
	memset(p + n->cap, 0, cap - n->cap);
	n->data = p;
	n->cap = cap;
}

/* ------------------------------------------------------------------ */
/* log da flash (#P)                                                   */

/*
 * Grava um registro no log.  `payload' so' para Logwrite, `name' so' para
 * Logcreate.  Devolve 0 ou -1 (log cheio / erro de escrita / sem
 * particao).  Chamado com o fs travado.
 */
static int
logappend(Rfs *fs, int op, ulong id, ulong parent, ulong perm, ulong off,
	char *name, void *payload, ulong len)
{
	uchar rec[Rechdr + Recmaxpay];
	uchar chk[4];
	ulong size, sum;

	if(!fs->persist || !flashwrok || fs->readonly)
		return -1;
	if(op == Logwrite && len > Recmaxpay)
		return -1;

	memset(rec, 0, sizeof rec);
	put32(rec+0, Recmagic);
	rec[4] = Recver;
	rec[5] = op;
	put32(rec+8, id);
	put32(rec+12, parent);
	put32(rec+16, perm);
	put32(rec+20, off);
	put32(rec+24, len);
	if(name != nil)
		strncpy((char*)rec+32, name, KNAMELEN-1);
	size = (Rechdr + len + 3) & ~3UL;
	if(size > Sectorsize)
		return -1;

	/* acha setor e offset: registro inteiro dentro de um setor */
	for(;;){
		if(fs->logused + size > Sectorsize){
			fs->logsect += Sectorsize;
			fs->logused = 0;
		}
		if(fs->logsect + Sectorsize > flashwrlen){
			fs->readonly = 1;
			print("datafs: log cheio; `echo compact > /data/ctl'\n");
			return -1;
		}
		if(fs->logused != 0)
			break;
		/*
		 * Setor novo.  NAO se apaga no caminho quente (round 84.2):
		 * o erase e' a operacao mais longa e mais arriscada da
		 * flash e travar o sistema por 50-400 ms no meio de um
		 * toque nao se paga.  O log e' append-only e a `data' tem
		 * 496 setores; se o setor nao estiver apagado (rabo de uma
		 * queda, ou log que deu a volta), o FS fica somente
		 * leitura e o `compact' (explicito) limpa tudo.
		 */
		if(flashwrread(fs->logsect, chk, 4) != 0 ||
		   le32(chk) != 0xffffffff){
			fs->readonly = 1;
			print("datafs: log cheio (setor 0x%ux nao apagado); `echo compact > /data/ctl'\n",
				fs->logsect);
			return -1;
		}
		break;
	}

	/* payload no lugar ANTES da soma (o replay soma o payload real) */
	if(payload != nil && len > 0)
		memmove(rec+Rechdr, payload, len);

	/* soma sobre 0..27 + nome (32..59) + payload */
	sum = sum31(0, rec, 28);
	sum = sum31(sum, rec+32, 28);
	sum = sum31(sum, rec+Rechdr, len);
	put32(rec+28, sum);

	if(flashwrprog(fs->logsect + fs->logused, rec, size) != 0){
		fs->readonly = 1;
		print("datafs: falha de escrita no flash (log em 0x%ux)\n",
			fs->logsect + fs->logused);
		return -1;
	}
	fs->logused += size;
	fs->logbytes += size;
	return 0;
}

/*
 * Replay: le' os registros desde o inicio e reconstroi a arvore.  Para
 * no primeiro registro invalido (magic/versao/soma) -- e' assim que o log
 * "termina" e o que descarta um registro parcial de queda de energia.
 */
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
			error("sem espaco (RAM)");
		grow(fs, n, len);
		memset(n->data + n->length, 0, len - n->length);
		fs->nbytes += len - n->length;
		n->length = len;
	}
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
		error("arquivo grande demais");
	if(len == n->length)
		return;
	if(len > n->length && fs->nbytes + (len - n->length) > Maxtotal)
		error("sem espaco (RAM)");
	if(fs->persist && logappend(fs, Logtrunc, n->id, 0, 0, len, nil, nil, 0) != 0)
		error(fs->readonly ? "somente leitura (imagem sem escrita)" :
			"log da flash cheio ou com erro (ver /data/ctl)");
	settrunc(fs, n, len);
}

static void
logreplay(Rfs *fs)
{
	uchar rec[Rechdr + Recmaxpay];
	uchar chk[4];
	ulong sect, used, size, sum, len, id, parent, perm, off;
	ulong endsect, endused;
	int op, empty;
	Rnode *dir, *n;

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
	fs->logn = 0;
	ctlid = 0;

	sect = 0;
	used = 0;
	empty = 1;
	endsect = 0;
	endused = 0;
	while(sect + Sectorsize <= flashwrlen){
		used = 0;
		for(;;){
			if(used + Rechdr > Sectorsize)
				break;
			if(flashwrread(sect + used, rec, Rechdr) != 0)
				goto done;
			if(le32(rec) != Recmagic || rec[4] != Recver)
				break;
			len = le32(rec+24);
			if(len > Recmaxpay)
				break;
			if(flashwrread(sect + used + Rechdr, rec+Rechdr, len) != 0)
				break;
			sum = sum31(0, rec, 28);
			sum = sum31(sum, rec+32, 28);
			sum = sum31(sum, rec+Rechdr, len);
			if(sum != le32(rec+28))
				break;

			op = rec[5];
			id = le32(rec+8);
			parent = le32(rec+12);
			perm = le32(rec+16);
			off = le32(rec+20);
			switch(op){
			case Logcreate:
				dir = idnode(fs, parent);
				if(dir == nil || !dir->isdir || idnode(fs, id) != nil)
					break;
				if(countnodes(fs) >= Maxnodes)
					break;
				n = newnode(fs, dir, (char*)rec+32, (perm & DMDIR) != 0,
					perm & 0777, id);
				if(parent == 0 && strcmp((char*)rec+32, "ctl") == 0)
					ctlid = n->id;
				break;
			case Logwrite:
				n = idnode(fs, id);
				if(n == nil || n->isdir || off + len > Maxfile)
					break;
				if(fs->nbytes + len > Maxtotal)
					break;
				grow(fs, n, off + len);
				if(off > n->length)
					memset(n->data + n->length, 0, off - n->length);
				memmove(n->data + off, rec+Rechdr, len);
				if(off + len > n->length){
					fs->nbytes += off + len - n->length;
					n->length = off + len;
				}
				break;
			case Logtrunc:
				n = idnode(fs, id);
				if(n == nil || n->isdir || off > Maxfile)
					break;
				if(off > n->length && fs->nbytes + (off - n->length) > Maxtotal)
					break;		/* settrunc daria error() aqui */
				settrunc(fs, n, off);
				break;
			case Logremove:
				n = idnode(fs, id);
				if(n != nil && n->parent >= 0)
					freenode(fs, n);
				break;
			}
			fs->logn++;
			size = (Rechdr + len + 3) & ~3UL;
			used += size;
		}
		if(used == 0){
			empty = 1;
			break;
		}
		empty = 0;
		endsect = sect;
		endused = used;
		sect += Sectorsize;
	}

done:
	/*
	 * Onde continuar escrevendo:
	 *   - setor vazio (used == 0): o log acaba aqui, append neste setor;
	 *   - setor com registros e rabo apagado: continua nele;
	 *   - setor com registros e rabo sujo (queda no meio): pula para o
	 *     proximo -- nao se escreve em cima do que pode estar meio
	 *     programado (o replay pararia antes).
	 */
	/*
	 * O append vai no ULTIMO setor que tem registros, se o rabo dele
	 * ainda estiver apagado; senao no setor seguinte.  (Antes usava-se
	 * `sect', que o laco ja' tinha avancado para o primeiro setor
	 * vazio: o log pulava o resto do setor a cada boot e gastava um
	 * setor por boot -- e o "setor novo" era sempre testado.)
	 */
	if(endsect == 0 && endused == 0){
		fs->logsect = 0;
		fs->logused = 0;
	}else if(endused + 4 <= Sectorsize &&
	   flashwrread(endsect + endused, chk, 4) == 0 && le32(chk) == 0xffffffff){
		fs->logsect = endsect;
		fs->logused = endused;
	}else{
		fs->logsect = endsect + Sectorsize;
		fs->logused = 0;
	}
	if(!empty && fs->logsect + Sectorsize > flashwrlen){
		fs->readonly = 1;
		print("datafs: log cheio no boot; `echo compact > /data/ctl'\n");
	}
	print("datafs: replay: %lud registros, %d nos, %lud bytes de dados; append em 0x%ux+%lud\n",
		fs->logn, countnodes(fs), fs->nbytes, fs->logsect, fs->logused);
}

/*
 * Compactacao: apaga a particao inteira e reemite a arvore viva (pais
 * antes dos filhos).  Roda a pedido (`echo compact > /data/ctl`), nunca
 * no boot -- apaga a particao de uma vez, entao uma queda no meio perde
 * o log (o que esta' na RAM continua valido ate' o reboot).
 */
static void
datacompact(void)
{
	Rfs *fs;
	ulong i, j, s, order[Maxnodes], no, pay;
	Rnode *n;
	int fail;

	fs = &datafs;
	if(!fs->persist || !flashwrok){
		print("datafs: compact: particao indisponivel\n");
		return;
	}
	if(fs->readonly){
		print("datafs: compact: a particao esta' somente-leitura nesta imagem\n");
		return;
	}
	qlock(&fs->QLock);
	if(waserror()){
		qunlock(&fs->QLock);
		nexterror();
	}
	print("datafs: compact: %lud setores da particao `data'\n",
		flashwrlen/Sectorsize);
	fail = 0;
	for(s = 0; s < flashwrlen; s += Sectorsize){
		if(flashwrerase(s, Sectorsize) != 0){
			fail = 1;
			break;
		}
	}
	if(fail){
		fs->readonly = 1;
		print("datafs: compact: erase falhou em 0x%lux\n", s);
		poperror();
		qunlock(&fs->QLock);
		return;
	}
	fs->logsect = 0;
	fs->logused = 0;
	fs->logbytes = 0;
	fs->logn = 0;
	fs->readonly = 0;

	/* BFS a partir da raiz: pai sempre antes do filho */
	no = 0;
	order[no++] = 0;
	for(i = 0; i < no && no < Maxnodes; i++)
		for(j = 1; j < Maxnodes; j++)
			if(fs->node[j].used && (ulong)fs->node[j].parent == order[i] &&
			   no < Maxnodes)
				order[no++] = j;

	for(i = 0; i < no; i++){
		n = &fs->node[order[i]];
		if(n->parent >= 0){
			if(logappend(fs, Logcreate, n->id, fs->node[n->parent].id,
			    n->perm, 0, n->name, nil, 0) != 0){
				fail = 1;
				break;
			}
		}
		if(n->isdir || n->length == 0)
			continue;
		for(pay = 0; pay < n->length; pay += Recmaxpay){
			ulong chunk = n->length - pay;

			if(chunk > Recmaxpay)
				chunk = Recmaxpay;
			if(logappend(fs, Logwrite, n->id, 0, 0, pay, nil,
			    n->data + pay, chunk) != 0){
				fail = 1;
				break;
			}
		}
		if(fail)
			break;
	}
	print("datafs: compact: %s (%lud KB, %lud registros, %d nos)\n",
		fail ? "FALHOU" : "ok", fs->logbytes/1024, fs->logn, countnodes(fs));
	poperror();
	qunlock(&fs->QLock);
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
			rtrunc(fs, n, 0);
		poperror();
		qunlock(&fs->QLock);
	}
	return c;
}

/* wstat: so' o tamanho (truncate); o resto continua sem suporte */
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
	if((d.name[0] != 0 && strcmp(d.name, node->name) != 0) ||
	   (d.mode != ~0UL && (d.mode & 0777) != (node->perm & 0777)))
		error(Eperm);
	if(d.length != ~0LL){
		if(d.length < 0 || d.length > maxfile(fs))
			error("arquivo grande demais");
		rtrunc(fs, node, d.length);
	}
	poperror();
	qunlock(&fs->QLock);
	return n;
}

static void
rclose(Chan *c)
{
	USED(c);
}

/* ------------------------------------------------------------------ */
/* /data/ctl                                                           */

static long
ctlread(Rfs *fs, void *va, long n, vlong off)
{
	char buf[256];
	int len;

	len = snprint(buf, sizeof buf,
		"datafs %s: %lud KB de %lud, %lud registros, %lud bytes, %d nos\n",
		fs->readonly ? "somente leitura" : "grava",
		fs->logbytes/1024, flashwrlen/1024, fs->logn, fs->nbytes,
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
		datacompact();
		return n;
	}
	if(strncmp(buf, "status", 6) == 0){
		print("datafs: %lud KB de %lud, %lud registros, %d nos, %lud bytes, %s\n",
			fs->logbytes/1024, flashwrlen/1024, fs->logn,
			countnodes(fs), fs->nbytes,
			fs->readonly ? "somente leitura" : "grava");
		return n;
	}
	if(strncmp(buf, "sync", 4) == 0)
		return n;
	error("datafs ctl: use compact, status ou sync");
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
		error("arquivo grande demais");
	if(fs->persist && ctlid != 0 && node->id == ctlid){
		poperror();
		qunlock(&fs->QLock);
		return ctlwrite(fs, va, n);
	}

	grown = 0;
	if(off + n > node->length)
		grown = off + n - node->length;
	if(fs->nbytes + grown > Maxtotal)
		error("sem espaco (RAM)");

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
		while(done < n){
			chunk = n - done;
			if(chunk > Recmaxpay)
				chunk = Recmaxpay;
			if(logappend(fs, Logwrite, node->id, 0, 0, off + done, nil,
			    (uchar*)va + done, chunk) != 0){
				if(done > 0)
					break;
				error(fs->readonly ? "somente leitura (imagem sem escrita)" :
					"log da flash cheio ou com erro (ver /data/ctl)");
			}
			wapply(fs, node, off + done, (uchar*)va + done, chunk);
			done += chunk;
		}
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
			error("nome invalido");
		if(findchild(fs, dir, name) != nil)
			error(Eexist);
		if(countnodes(fs) >= Maxnodes)
			error("sem nos livres");
		if(logappend(fs, Logcreate, fs->nextid + 1, dir->id,
		    perm & (DMDIR|0777), 0, name, nil, 0) != 0)
			error(fs->readonly ? "somente leitura (imagem sem escrita)" :
				"log da flash cheio ou com erro (ver /data/ctl)");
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
		error("diretorio nao esta' vazio");
	if(fs->persist && logappend(fs, Logremove, n->id, 0, 0, 0, nil, nil, 0) != 0)
		error("log da flash cheio ou com erro (ver /data/ctl)");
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
 * Primeira vez (log vazio): cria a arvore padrao.  Tudo passa pelo log,
 * entao o proximo boot ja' encontra isso.  Idempotente: nome que ja'
 * existe nao e' recriado.
 */
static void
mkdefaults(Rfs *fs)
{
	Rnode *root, *lib, *ndb, *n;
	char *cfg =
		"# /data/lib/ndb/local -- configuracoes deste aparelho (ndb(6), attrdb)\n"
		"# O /lib/ndb/local le' este arquivo primeiro: o que estiver aqui vence.\n";
	ulong len;

	root = &fs->node[0];
	len = strlen(cfg);

	if((n = findchild(fs, root, "ctl")) != nil)
		ctlid = n->id;
	else if((n = mklog(fs, root, "ctl", 0)) != nil)
		ctlid = n->id;

	lib = findchild(fs, root, "lib");
	if(lib == nil)
		lib = mklog(fs, root, "lib", 1);
	if(lib == nil)
		return;
	ndb = findchild(fs, lib, "ndb");
	if(ndb == nil)
		ndb = mklog(fs, lib, "ndb", 1);
	if(ndb == nil)
		return;
	if(findchild(fs, ndb, "local") != nil)
		return;

	n = mklog(fs, ndb, "local", 0);
	if(n == nil)
		return;
	/* o conteudo vai como um registro de write, depois do create */
	if(logappend(fs, Logwrite, n->id, 0, 0, 0, nil, cfg, len) != 0)
		return;
	grow(fs, n, len);
	memmove(n->data, cfg, len);
	n->length = len;
	fs->nbytes += len;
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
		print("datafs: sem a particao `data' -- /data so' com a raiz (fw ok=%d base=0x%ux len=%lud)\n",
			flashwrok, flashwrbase, flashwrlen);
		return;
	}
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
	print("datafs: /data SOMENTE LEITURA (imagem sem escrita)\n");
#endif
	print("datafs: /data pronto (%d nos, %lud bytes)\n", countnodes(fs), fs->nbytes);
}
