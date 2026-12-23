#include "../apps/show_host_android/media/video_buffer.hpp"

#include <cstdio>
#include <cstdlib>

using namespace kirakara::show::android;

namespace {
void expect(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}
}

int main() {
    VideoBuffer window;
    expect(!window.covers(0, window.endUs), "empty queue covered zero");
    window.append(10'000, 40'000);
    expect(!window.covers(0, window.endUs), "future-only output covered the start");
    expect(window.covers(54'166, window.endUs) && !window.covers(54'167, window.endUs),
           "timestamp tolerance differs from 1/240 s");
    window.append(50'000, 40'000);
    window.append(550'000, 40'000);
    window.append(590'000, 40'000);
    expect(window.frames == 4 && window.endUs == 630'000, "lost sparse decoded frame");
    expect(window.continuousUs == 90'000, "Cast bridged a discontinuous PTS gap");
    expect(window.covers(300'000, window.endUs) && !window.covers(300'000, window.continuousUs),
           "Stage and Cast should disagree on a sparse gap");
    expect(window.tail(window.endUs, 630'000) && !window.tail(window.continuousUs, 630'000),
           "a distant frame made the continuous prefix reach the tail");
    expect(!window.tail(window.endUs, 0), "unknown duration was treated as EOF");
    window.eos = true;
    expect(window.tail(window.continuousUs, 0), "confirmed EOS lost its last picture");
    return 0;
}
