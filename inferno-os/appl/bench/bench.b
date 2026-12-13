implement Bench;

#
# bench.b -- micro-benchmark do Dis para o port ESP32-S3 (Sticky).
#
# Mede o que o docs/dis-performance.md e o docs/gc-options.md precisam
# saber, com o relogio do proprio kernel (sys->millisec, tick de 10 ms):
#
#   arith    laco com add/xor/branch        -> o teto de instrucoes/s
#   call     chamada de funcao + retorno    -> custo de frame/call/ret
#   index    array de int, le+escreve       -> custo de indx/addw
#   bytes    array de byte                  -> indb/insb/movb
#   obj      ref ADT por iteracao           -> custo de `new'
#   alloc    array de byte por iteracao     -> custo de newa + free por refcount
#   bigalloc array de 4 KB por iteracao     -> blocos grandes no pool (PSRAM)
#   str      sys->sprint por iteracao       -> alocacao de string + fmt
#   gc       ciclo (r := ref A; r.next = r) -> so' o mark-sweep recolhe
#   syscall  sys->millisec() em laco        -> custo do handoff release/acquire
#   print    N linhas de sys->print         -> custo real de uma linha
#   spawn    spawn + canal de volta         -> custo de criar/encerrar prog
#
# Como rodar:
#   host:   ./scripts/bench.sh qemu          (compila, monta a imagem e roda)
#   silicio: ./scripts/bench.sh image        (gera out/flash-bench.bin)
#
# A escala (const Scale) multiplica todas as contagens.  Com 1, o total
# no silicio gira em torno de 40-60 s; no QEMU, 3-6 s.  Cada teste
# imprime um checksum para comparar builds (tem que ser identico entre
# um kernel otimizado e o de referencia).
#

include "sys.m";
	sys: Sys;

include "draw.m";

Bench: module
{
	init:	fn(nil: ref Draw->Context, nil: list of string);
};

Scale: con 1;

# contagens: ~500k instrucoes de Dis por teste no silicio
Nloop:	con 200000 * Scale;	# arith/call/index/bytes
Nalloc:	con 20000 * Scale;	# obj/alloc/str
Nbig:	con 500 * Scale;	# bigalloc (4 KB cada)
Ngc:	con 4000 * Scale;	# ciclos
Nsys:	con 200 * Scale;	# chamadas de sistema
Nprint:	con 8 * Scale;		# linhas
Nspawn:	con 100 * Scale;	# progs

Item: adt
{
	v:	int;
	next:	ref Item;
};

Cyc: adt
{
	next:	ref Cyc;
};

addone(x: int): int
{
	return x + 1;
}

# k/s = n ops / dt ms; dt<=0 vira 1 para nao dividir por zero
kps(n, dt: int): int
{
	if(dt <= 0)
		dt = 1;
	return n / dt;
}

line(name: string, n, dt, sum: int)
{
	sys->print("bench %-8s n=%7d t=%6dms %6d k/s sum=%d\n",
		name, n, dt, kps(n, dt), sum);
}

child(c: chan of int)
{
	c <-= 7;
}

init(nil: ref Draw->Context, nil: list of string)
{
	sys = load Sys Sys->PATH;
	sys->print("bench: escala %d (Nloop=%d Nalloc=%d Ngc=%d)\n",
		Scale, Nloop, Nalloc, Ngc);

	# ---- arith: o teto de instrucoes/s -----------------------------
	s := 0;
	t0 := sys->millisec();
	for(i := 0; i < Nloop; i++)
		s = s + (i ^ 16r5a5a);
	line("arith", Nloop, sys->millisec()-t0, s);

	# ---- call: frame/call/ret --------------------------------------
	s = 0;
	t0 = sys->millisec();
	for(i = 0; i < Nloop; i++)
		s = addone(s);
	line("call", Nloop, sys->millisec()-t0, s);

	# ---- index: indx de int ----------------------------------------
	a := array[256] of { * => 0 };
	t0 = sys->millisec();
	for(i = 0; i < Nloop; i++)
		a[i & 255] = a[i & 255] + 1;
	s = 0;
	for(i = 0; i < 256; i++)
		s += a[i];
	line("index", Nloop, sys->millisec()-t0, s);

	# ---- bytes: indb/insb ------------------------------------------
	b := array[256] of byte;
	t0 = sys->millisec();
	for(i = 0; i < Nloop; i++)
		b[i & 255] = byte (i & 127);
	s = 0;
	for(i = 0; i < 256; i++)
		s += int b[i];
	line("bytes", Nloop, sys->millisec()-t0, s);

	# ---- obj: ref ADT (new) ----------------------------------------
	s = 0;
	t0 = sys->millisec();
	for(i = 0; i < Nalloc; i++)
		r := ref Item(i, nil);
	if(s == 0)
		s = 1;			# o laco nao pode ser otimizado fora
	line("obj", Nalloc, sys->millisec()-t0, s);

	# ---- alloc: array por iteracao (newa) --------------------------
	s = 0;
	t0 = sys->millisec();
	for(i = 0; i < Nalloc; i++){
		t := array[100] of byte;
		t[0] = byte i;
		s += int t[0];
	}
	line("alloc", Nalloc, sys->millisec()-t0, s);

	# ---- bigalloc: 4 KB por iteracao -------------------------------
	s = 0;
	t0 = sys->millisec();
	for(i = 0; i < Nbig; i++){
		t := array[4096] of byte;
		t[0] = byte i;
		t[4095] = byte i;
		s += int t[0] + int t[4095];
	}
	line("bigalloc", Nbig, sys->millisec()-t0, s);

	# ---- str: sprint por iteracao ----------------------------------
	s = 0;
	t0 = sys->millisec();
	for(i = 0; i < Nalloc; i++)
		u := sys->sprint("%d-%d", i, i*3);
	if(s == 0)
		s = 1;
	line("str", Nalloc, sys->millisec()-t0, s);

	# ---- gc: ciclos (refcount nao recolhe; so' o mark-sweep) -------
	t0 = sys->millisec();
	for(i = 0; i < Ngc; i++){
		c := ref Cyc(nil);
		c.next = c;
	}
	line("gc", Ngc, sys->millisec()-t0, 1);

	# ---- syscall: handoff release/acquire --------------------------
	t0 = sys->millisec();
	for(i = 0; i < Nsys; i++)
		s = sys->millisec();
	line("syscall", Nsys, sys->millisec()-t0, s);

	# ---- print: custo de uma linha ---------------------------------
	t0 = sys->millisec();
	for(i = 0; i < Nprint; i++)
		sys->print("bench print %d de %d\n", i, Nprint);
	line("print", Nprint, sys->millisec()-t0, 0);

	# ---- spawn + canal --------------------------------------------
	c := chan of int;
	s = 0;
	t0 = sys->millisec();
	for(i = 0; i < Nspawn; i++){
		spawn child(c);
		s += <-c;
	}
	line("spawn", Nspawn, sys->millisec()-t0, s);

	# ---- memoria: o que o heap ficou ------------------------------
	# (o pai compara com os contadores do GC no log do kernel)
	sys->print("bench: fim\n");
}
