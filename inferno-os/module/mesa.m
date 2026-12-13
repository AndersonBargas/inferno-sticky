# mesa.m — modelo e schema da Mesa (fase 1).
#
# O YAML descreve "o que" (titulo, status, workspaces, tiles); este modulo
# valida e entrega uma Config pronta.  Quem decide "como" desenhar e' o
# mesa.dis.
#
# Versao do schema: 1 (campo `schema:` no topo do arquivo).

Mesa: module
{
	PATH: con "/dis/lib/mesaschema.dis";

	Tile: adt {
		ctype:	string;		# type no YAML; "type" e' palavra reservada em Limbo
		span:	int;		# 1 ou 2 colunas
		source:	string;		# dado estatico da fase 1 (ou caminho, fase 2)
		line:	int;
		col:	int;
	};

	Workspace: adt {
		id:	string;		# "01".."07"
		name:	string;
		wtype:	string;		# "panel", "ficha" ou "app"
		app:	string;		# opcional
		tiles:	list of ref Tile;
		line:	int;
		col:	int;
	};

	Config: adt {
		schema:	int;
		title:	string;
		clock:	int;
		battery:	int;
		workspaces:	list of ref Workspace;
	};

	readconfig:	fn(path: string): (ref Config, string);
	parse:	fn(text: string, file: string): (ref Config, string);
	default:	fn(): ref Config;
	find:	fn(c: ref Config, id: string): ref Workspace;
};
