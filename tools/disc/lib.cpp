// The app's DiscOptics.h for preview.py and the test (built as a library).
#include "../../ios/PS2Mobile/DiscOptics.h"
using namespace optics;
extern "C" {
void disc_back(uint8_t* px, int n, const float* right, const float* down, int blue) { discBack(px, n, {right[0], right[1], right[2]}, {down[0], down[1], down[2]}, blue != 0); }
void disc_gloss(uint8_t* px, int n, const float* right, const float* down) { gloss(px, n, {right[0], right[1], right[2]}, {down[0], down[1], down[2]}); }
int find_disc(const uint8_t* px, int w, int h, float* out) { const Circle c = findDisc({px, w, h}); out[0] = c.x; out[1] = c.y; out[2] = c.r; return c.sure; }
int find_paper(const uint8_t* px, int w, int h, float* out) {
    const Photo p{px, w, h}; const Box b = findPaper(p); const Folds f = findFolds(p, b);
    out[0] = b.x0; out[1] = b.y0; out[2] = b.x1; out[3] = b.y1; out[4] = f.from; out[5] = f.to; return f.sure;
}
}
