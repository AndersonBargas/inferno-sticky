typedef struct{char *name; long sig; void (*fn)(void*); int size; int np; uchar map[16];} Runtab;
Runtab Prefabmodtab[]={
	"Element.adjust",0x641add7c,Element_adjust,48,2,{0x0,0x80,},
	"Element.append",0xb54d9eb5,Element_append,40,2,{0x0,0xc0,},
	"Compound.box",0xa348e0b5,Compound_box,56,2,{0x0,0x98,},
	"Element.clip",0x1eff4f5b,Element_clip,56,2,{0x0,0x80,},
	"Compound.draw",0x650eef67,Compound_draw,40,2,{0x0,0x80,},
	"Element.elist",0x9513dc0c,Element_elist,48,2,{0x0,0xc0,},
	"Compound.highlight",0xe80b04dd,Compound_highlight,48,2,{0x0,0xc0,},
	"Element.icon",0xd4099602,Element_icon,64,2,{0x0,0x86,},
	"Compound.iconbox",0x3d30380,Compound_iconbox,56,2,{0x0,0x9c,},
	"Element.layout",0xed26fcf6,Element_layout,64,2,{0x0,0xc0,},
	"Compound.layoutbox",0x90dc9c7,Compound_layoutbox,64,2,{0x0,0x86,},
	"Compound.redraw",0xf9122e75,Compound_redraw,56,2,{0x0,0x80,},
	"Element.scroll",0x6700ca36,Element_scroll,48,2,{0x0,0x80,},
	"Compound.scroll",0x85d8c2a2,Compound_scroll,48,2,{0x0,0xc0,},
	"Compound.select",0x98bd0202,Compound_select,48,2,{0x0,0xd0,},
	"Element.separator",0xd4099602,Element_separator,64,2,{0x0,0x86,},
	"Element.show",0xb54d9eb5,Element_show,40,2,{0x0,0xc0,},
	"Compound.show",0xdd318a2f,Compound_show,40,2,{0x0,0xc0,},
	"Compound.tagselect",0x98bd0202,Compound_tagselect,48,2,{0x0,0xd0,},
	"Element.text",0xae479a80,Element_text,64,2,{0x0,0xc0,},
	"Compound.textbox",0x436433aa,Compound_textbox,64,2,{0x0,0x86,},
	"Element.translate",0x6700ca36,Element_translate,48,2,{0x0,0x80,},
	0
};
#define Prefabmodlen	22
