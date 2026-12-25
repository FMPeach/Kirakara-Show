#include "../apps/show_host_android/cast/cast_timing.hpp"

#include <cstdlib>
#include <iostream>

namespace {

using namespace kirakara::show::android;

void expect(bool condition, const char* message) {
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(1);
}

void cadence(int fps, int refresh) {
    constexpr int64_t origin = 53'000'000'000'000;
    CastTiming clock(fps);
    int submitted = 0;
    int64_t samples = 0;
    for (int64_t i = 0; i < 60 * refresh; ++i) {
        const auto vsync = origin + i * 1'000'000'000 / refresh;
        if (!clock.due(vsync)) continue;
        expect(!clock.due(vsync), "duplicate submission");
        expect(clock.pts() == submitted * (90'000 / fps), "video skipped a slot");
        expect(clock.encodedPts(clock.timestampNs() / 1000) == clock.pts(),
               "timestamp rounded to wrong PTS");
        expect(samples * 90'000 == clock.pts() * 48'000, "PCM drift");
        samples += clock.pcmFrames(48'000);
        ++submitted;
    }
    expect(submitted == fps * 60 && samples == 48'000 * 60, "wrong presentation rate");
}

void offscreenCadence(int fps) {
    constexpr int64_t origin = 40'000'000'000'000;
    CastTiming clock(fps);
    int64_t now = origin, samples = 0;
    expect(clock.nextDeadlineNs() == 0, "Cast waited for a display callback at startup");
    // No display events: rendering takes variable time and the looper rounds
    // up to milliseconds. Control wakeups must not move the next deadline.
    for (int i = 0; i < 600 * fps; ++i) {
        const auto deadline = clock.nextDeadlineNs();
        if (i) {
            expect(deadline == origin + int64_t(i) * 1'000'000'000 / fps, "deadline drift");
            now += (deadline - now + 999'999) / 1'000'000 * 1'000'000;
        }
        expect(now >= deadline && clock.due(now), "missed offscreen deadline");
        expect(clock.pts() == i * (90'000 / fps) && clock.pts() * 48'000 == samples * 90'000,
               "offscreen A/V drift");
        samples += clock.pcmFrames(48'000);
        now += (i % 13 + 1) * 1'000'000;
        expect(clock.nextDeadlineNs() > now && !clock.due(now), "early wake duplicated a frame");
    }
    expect(samples == 600 * 48'000, "offscreen PCM count changed");
}

void stalls(int fps) {
    CastTiming clock(fps);
    expect(clock.due(0) && clock.pts() == 0, "missing first frame");
    expect(clock.due(100'000'000) && clock.pts() == 9000 &&
           clock.pcmFrames(48'000) == 4800, "late picture lost audio");
    expect(!clock.due(99'000'000), "old vsync repeated a frame");
    expect(clock.due(10'100'000'000) && clock.pts() == 27'000 &&
           clock.pcmFrames(48'000) == 9600, "resume debt not capped at 200 ms");
    expect(clock.nextDeadlineNs() == 10'100'000'000 + 1'000'000'000 / fps,
           "sleep caused a catch-up burst");
    expect(clock.due(10'100'000'000 + 1'000'000'000 / fps) &&
           clock.pts() == 27'000 + 90'000 / fps &&
           clock.pcmFrames(48'000) == 48'000 / fps, "failed to re-anchor on resume");
}

} // namespace

int main() {
    constexpr int widths[]{1920, 1280, 1920, 1280};
    constexpr int rates[]{60, 60, 30, 30};
    static_assert(std::size(castProfiles) == std::size(widths));
    for (size_t i = 0; i < std::size(castProfiles); ++i) {
        const auto profile = castProfiles[i];
        expect(profile.width == widths[i] && profile.height * 16 == widths[i] * 9 &&
               profile.fps == rates[i], "unexpected hardware fallback order");
    }
    for (int fps : {60, 30}) {
        for (int hz : {60, 90, 120}) cadence(fps, hz);
        offscreenCadence(fps);
        stalls(fps);
    }
}
