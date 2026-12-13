typedef struct{char *name; long sig; void (*fn)(void*); int size; int np; uchar map[16];} Runtab;
Runtab Prefabmodtab[]={
	"Element.adjust",0x0,Element_adjust,48,2,{0x0,0x80,},
	"Element.append",0x0,Element_append,40,2,{0x0,0xc0,},
	"Compound.box",0x0,Compound_box,56,2,{0x0,0x98,},
	"Element.clip",0x0,Element_clip,56,2,{0x0,0x80,},
	"Compound.draw",0x0,Compound_draw,40,2,{0x0,0x80,},
	"Element.elist",0x0,Element_elist,48,2,{0x0,0xc0,},
	"Compound.highlight",0x0,Compound_highlight,48,2,{0x0,0xc0,},
	"Element.icon",0x0,Element_icon,64,2,{0x0,0x86,},
	"Compound.iconbox",0x0,Compound_iconbox,56,2,{0x0,0x9c,},
	"Element.layout",0x0,Element_layout,64,2,{0x0,0xc0,},
	"Compound.layoutbox",0x0,Compound_layoutbox,64,2,{0x0,0x86,},
	"Compound.redraw",0x0,Compound_redraw,56,2,{0x0,0x80,},
	"Element.scroll",0x0,Element_scroll,48,2,{0x0,0x80,},
	"Compound.scroll",0x0,Compound_scroll,48,2,{0x0,0xc0,},
	"Compound.select",0x0,Compound_select,48,2,{0x0,0xd0,},
	"Element.separator",0x0,Element_separator,64,2,{0x0,0x86,},
	"Element.show",0x0,Element_show,40,2,{0x0,0xc0,},
	"Compound.show",0x0,Compound_show,40,2,{0x0,0xc0,},
	"Compound.tagselect",0x0,Compound_tagselect,48,2,{0x0,0xd0,},
	"Element.text",0x0,Element_text,64,2,{0x0,0xc0,},
	"Compound.textbox",0x0,Compound_textbox,64,2,{0x0,0x86,},
	"Element.translate",0x0,Element_translate,48,2,{0x0,0x80,},
	0
};
#define Prefabmodlen	22
