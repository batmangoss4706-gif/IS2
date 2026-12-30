// Easing (small cores) on a made-up phone: work per vblank for each thread, cores of two sizes, energy for both.
#include "ps2core/easing.h"
#include <cstdio>
#include <cstdlib>

using ps2::Easing;
namespace {
int bad = 0;
void want(bool ok, const char* what) { if (!ok) { std::printf("FAIL %s\n", what); ++bad; } }

struct Phone {
    double slow = 2.2, smallCost = 0.55;                     // how much longer, and what a unit of work costs there
    double ee = 4, vu = 2, gs = 1.5, draw = 2;               // milliseconds of work a vblank on a big core
    bool half = false, power = true;
    Easing e;
    int late = 0, changes = 0; double joules = 0;
    int vb = 0;
    void second(double spikeAt = -1, double spike = 0) {
        double w = 0;
        for (int i = 0; i < 60; ++i, ++vb) {
            const int l = e.level();
            double a = ee + (i == static_cast<int>(spikeAt) ? spike : 0);
            if (half) a = vb & 1 ? a * 1.8 : a * 0.2;
            const double te = a * (l >= 3 ? slow : 1), tv = vu * (l >= 2 ? slow : 1), td = (gs + draw) * (l >= 1 ? slow : 1);
            // The main thread waits for the others if they are the longer way.
            const double took = std::max(te, tv + td * 0.6);
            const double c = 0.0012;                         // joules for a millisecond on a big core
            w += c * (a * (l >= 3 ? smallCost : 1) + vu * (l >= 2 ? smallCost : 1) + (gs + draw) * (l >= 1 ? smallCost : 1));
            const double spare = (16.67 - took) / 1000;
            const bool overdue = half ? spare < 0 && last < 0 : spare < 0;
            last = spare;
            late += overdue;
            changes += e.vblank(spare, half);
        }
        joules += w;
        Easing::Second t;
        t.ee = ee / 16.67 * 100 * (e.level() >= 3 ? slow : 1); t.vu = vu / 16.67 * 100 * (e.level() >= 2 ? slow : 1);
        t.gs = gs / 16.67 * 100 * (e.level() >= 1 ? slow : 1); t.draw = draw / 16.67 * 100 * (e.level() >= 1 ? slow : 1);
        t.watts = power ? w : -1;
        changes += e.second(t);
    }
    double last = 1;
};
}

int main() {
    {
        Phone p; p.ee = 3;
        for (int s = 0; s < 120; ++s) p.second();
        want(p.e.level() == 3, "a light game ends up on the small cores altogether");
        want(p.late == 0, "without a late picture");
    }
    {
        Phone p; p.ee = 3; p.smallCost = 1.05;
        for (int s = 0; s < 600; ++s) p.second();
        want(p.e.level() <= 1, "a phone that saves nothing that way keeps to the big ones");
        want(p.changes <= 6, "and doesn't keep trying");
    }
    {
        Phone p; p.ee = 9;                                   // half of a big core: not for a small one
        for (int s = 0; s < 120; ++s) p.second();
        want(p.e.level() == 2 && p.late == 0, "a busy EE stays, the rest moves");
    }
    {
        Phone p; p.ee = 13.2;
        for (int s = 0; s < 120; ++s) p.second();
        want(p.e.level() == 0 && p.changes == 0, "no time to spare: nothing moves");
    }
    {
        // Every seventh second something takes long.
        Phone p; p.ee = 3;
        int seconds = 0;
        for (int s = 0; s < 1800; ++s, ++seconds) p.second(s % 7 == 3 ? 30 : -1, 6);
        std::printf("spikes: %d late in %d s, %d changes\n", p.late, seconds, p.changes);
        want(p.late <= 12, "a game with sudden work comes late seldom");
        Phone q; q.ee = 3; q.half = true; q.power = false;
        for (int s = 0; s < 200; ++s) q.second();
        want(q.e.level() == 3 && q.late == 0, "30 pictures a second, and no power meter");
    }
    {
        // A light scene, then a heavy one: back within a vblank or two.
        Phone p; p.ee = 3;
        for (int s = 0; s < 100; ++s) p.second();
        want(p.e.level() == 3, "light scene");
        p.ee = 9; p.second();
        want(p.e.level() == 0, "heavy scene: back at once");
        want(p.late <= 1, "with one late vblank at most");
        for (int s = 0; s < 100; ++s) p.second();
        want(p.e.level() == 2, "and what still fits goes back");
    }
    {
        Easing e; Easing::Second t; t.ee = 10;
        for (int s = 0; s < 60; ++s) { for (int i = 0; i < 60; ++i) e.vblank(0.012, false); e.second(t); }
        want(e.level() == 3, "on");
        t.allowed = false; e.second(t);
        want(e.level() == 0, "switched off");
    }
    if (!bad) std::puts("easing ok");
    return bad != 0;
}
