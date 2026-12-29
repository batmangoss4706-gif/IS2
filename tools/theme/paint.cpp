// The theme painter (ios/PS2Mobile/ThemePaint.h) as a library, so that themes can be looked at on a computer. See preview.py.
#include "../../ios/PS2Mobile/ThemePad.h"
extern "C" {
struct Pic { const uint8_t *px; int w, h; };
struct Lk { uint32_t shell, light, left, right, ink; float plain, metal, clear; int pale; };
static theme::Picture p(Pic a) { return {a.px, a.w, a.h}; }
static theme::Look look(const Lk *l) {
    theme::Look o; o.shell = l->shell; o.light = l->light; o.wallLeft = l->left; o.wallRight = l->right; o.ink = l->ink;
    o.plain = l->plain; o.metal = l->metal; o.clear = l->clear; o.pale = l->pale != 0; return o;
}
void paint_room(const Pic *l, int x, int y, float devices, const Lk *k, Pic film, uint8_t *out, int rows, int logo) {
    theme::Scene s; s.base = p(l[0]); s.devices = p(l[1]); s.wallLeft = p(l[2]); s.wallRight = p(l[3]); s.plain = p(l[4]); s.metal = p(l[5]); s.clear = p(l[6]);
    s.x = x; s.y = y; s.deviceLight = devices; s.logo = logo;
    theme::paint(s, look(k), theme::Film(p(film)), out, 0, rows);
}
void paint_pad(const Pic *l, const Lk *k, Pic film, uint8_t *out) {
    theme::Pad s; s.shape = p(l[0]); s.signs = p(l[1]); s.base = p(l[2]); s.plain = p(l[3]); s.metal = p(l[4]); s.held = p(l[5]);
    const theme::Film f(p(film));
    for (const theme::Control &c : theme::kControls) theme::paint(s, c, look(k), f, out, theme::kPadWidth);
}
void paint_tint(uint8_t *px, int count, const Lk *k) { theme::tint(px, size_t(count), look(k)); }
int pad_height() { return theme::kPadHeight; }
}
