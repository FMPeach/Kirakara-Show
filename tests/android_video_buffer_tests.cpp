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
    VideoBuffer stage;
    stage.append(0, 20'000);
    stage.waitingForBytes = true;
    expect(!stage.stageWait(0, 0, true, false), "low Stage runway paused audio early");
    expect(stage.stageWait(30'000, 0, true, false), "missing bytes failed to freeze Stage");
    stage.waitingForBytes = false;
    expect(!stage.stageWait(30'000, 0, true, false), "late local decode paused audio");
    expect(!stage.stageWait(0, 0, false, false), "ordinary user resume required high water");
    expect(stage.stageWait(0, 0, false, true), "pause bypassed an interrupted refill");
    expect(!stage.stageWait(0, 20'000, false, true), "tail waited for non-existent data");
    stage.append(20'000, 40'000);
    stage.append(60'000, 40'000);
    stage.waitingForBytes = true;
    expect(stage.stageWait(1, 0, false, true), "99,999 us released Stage");
    expect(!stage.stageWait(0, 0, false, true), "read-ahead vetoed a safe 100 ms resume");
    VideoBuffer fast;
    for (int i = 0; i < 5; ++i) fast.append(i * 8'000, 8'000);
    expect(!fast.stageWait(0, 0, false, true), "five high-rate frames did not release Stage");
    expect(fast.stageWait(38'000, 0, false, true), "stale five-frame queue reopened audio");
    stage.outputLimited = true;
    expect(!stage.stageWait(40'000, 0, false, true), "shallow codec deadlocked during refill");
    expect(stage.stageWait(110'000, 0, false, true), "output limit bypassed missing coverage");
    VideoBuffer cast;
    cast.append(0, 120'000);
    expect(!cast.castWait(86'000, 0, false), "34 ms paused Cast");
    expect(cast.castWait(87'000, 0, false), "33 ms did not pause Cast");
    expect(cast.castWait(1, 0, true), "Cast escaped before high water");
    expect(!cast.castWait(0, 0, true), "120 ms failed to resume Cast");
    expect(!cast.castWait(60'000, 0, false) && cast.castWait(60'000, 0, true),
           "Cast conflated manual resume and starvation");
    expect(fast.castWait(0, 0, true), "Stage's frame-count shortcut leaked into Cast");
    expect(!cast.castWait(114'000, 120'000, true), "Cast blocked the declared tail");
    expect(cast.castWait(140'000, 0, false), "an empty prefix advanced Cast");
    cast.eos = true;
    expect(!cast.castWait(140'000, 0, true), "Cast stalled on a retained final frame");
    VideoBuffer low;
    low.append(0, 30'000);
    const auto held = low.decide(10'000, 0, VideoPhase::playing, true);
    expect(held.wait && held.acceptPosition, "Cast discarded a covered candidate");
    const auto dry = low.decide(40'000, 0, VideoPhase::playing, true);
    expect(dry.wait && !dry.acceptPosition, "Cast advanced into a missing frame");
    low.outputLimited = true;
    expect(!low.decide(10'000, 0, VideoPhase::priming, true).wait,
           "a shallow codec repeatedly stalled at the Cast low watermark");
    return 0;
}
