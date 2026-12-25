#include "../apps/show_host_macos/media/video_refill.hpp"

#include <cstdlib>
#include <iostream>

namespace {
void expect(bool ok, const char* message) {
    if (!ok) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}
} // namespace

int main() {
    using kirakara::show::macos::VideoRefill;
    for (const double lead : {0.0, 0.6}) {
        VideoRefill refill;
        expect(!refill.observe(0, false, true, false), "cold start");
        expect(!refill.observe(1, true, true, false), "still playing");
        expect(!refill.observe(2, false, false, false), "late frame");
        expect(!refill.observe(3, false, true, true), "cache complete or video tail");
        refill.observe(3.5, true, false, false);
        expect(refill.observe(4, false, true, false), "network stall");
        expect(!refill.observe(4.1, false, true, false), "duplicate stall");
        expect(refill.wait(4.99 - lead, lead, true, false), "first hold released early");
        expect(!refill.wait(5 - lead, lead, true, false), "added delay after first hold");
        refill.observe(5, true, false, false);
        expect(refill.observe(14.5, false, true, false), "second stall");
        expect(refill.wait(16.49 - lead, lead, true, false), "repeat hold released early");
        expect(refill.wait(17, lead, false, false), "preroll is not ready");
        expect(!refill.wait(18, lead, true, false), "ready after deadline");
        refill.observe(19, true, false, false);
        expect(refill.observe(20, false, true, false), "stall before completion");
        expect(refill.wait(20.1, lead, false, true), "cache completion skipped preroll");
        expect(!refill.wait(20.2, lead, true, true), "completion retained extra hold");
        refill.observe(22, true, false, false);
        refill.observe(23, false, true, false);
        refill.pause();
        expect(!refill.pending() && !refill.observe(24, false, true, false), "pause");
        refill = {};
        expect(!refill.observe(25, false, true, false), "seek or new song");
        refill.observe(26, true, false, false);
        expect(refill.observe(27, false, true, false), "stall after seek");
        expect(!refill.wait(28 - lead, lead, true, false), "repeat penalty leaked across seek");
    }
}
