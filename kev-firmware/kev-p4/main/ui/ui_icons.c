/* Material Symbols helpers (see ui_icons.h). */

#include "ui_icons.h"

static void utf8_encode(uint32_t cp, char out[4])
{
    if (cp < 0x80u) {
        out[0] = (char)cp;
        out[1] = '\0';
    } else if (cp < 0x800u) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        out[2] = '\0';
    } else {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        out[3] = '\0';
    }
}

void ui_icon_set(lv_obj_t *label, uint32_t codepoint)
{
    char buf[4];
    utf8_encode(codepoint, buf);
    lv_label_set_text(label, buf);
}

lv_obj_t *ui_icon_create(lv_obj_t *parent, uint32_t codepoint,
                         const lv_font_t *font, uint32_t color)
{
    lv_obj_t *label = lv_label_create(parent);
    ui_icon_set(label, codepoint);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    return label;
}
