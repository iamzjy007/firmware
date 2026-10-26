#include <assert.h>
#include <stdlib.h>
#include <string.h>
int reader_alloc_fail;
#include READER_SOURCE

static int loads;
static unsigned glyph_width=2;
FT_Error FT_Load_Char(FT_Face face,FT_ULong cp,FT_Int32 flags) {
    (void)cp; (void)flags; loads++;
    static unsigned char bits[2]={0xc0,0xc0};
    face->glyph->advance.x=128;
    face->glyph->bitmap=(FT_Bitmap){.rows=2,.width=glyph_width,.pitch=1,.buffer=bits,.pixel_mode=FT_PIXEL_MODE_MONO};
    return 0;
}

int main(void) {
    FT_GlyphSlotRec glyph={0}; FT_SizeRec size={0};
    FT_FaceRec face={.glyph=&glyph,.size=&size};
    s_face=&face; s_ok=true; s_px=20;
    unsigned char fb[512]={0};
    font_ft_draw_line(fb,0,0,32,"A",0); assert(loads==1);
    font_ft_draw_line(fb,0,0,32,"A",0); assert(loads==1);
    s_arena_used=GLYPH_ARENA;
    font_ft_draw_line(fb,0,0,32,"B",0); assert(loads==2);
    assert(s_arena_used>0 && s_arena_used<GLYPH_ARENA);
    font_ft_draw_line(fb,0,0,32,"B",0); assert(loads==2);
    for (int i=0;i<GLYPH_SLOTS;i++) s_slots[i]=(glyph_cache_t){.px=20,.cp=999};
    font_ft_draw_line(fb,0,0,32,"C",0); assert(loads==3);
    glyph_width=257;
    font_ft_draw_line(fb,0,0,32,"D",0); assert(loads==4);
    font_ft_purge_cache(); reader_alloc_fail=1;
    font_ft_draw_line(fb,0,0,32,"E",0); assert(loads==5);
    return 0;
}
