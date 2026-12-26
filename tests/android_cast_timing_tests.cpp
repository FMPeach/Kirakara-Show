#include "../apps/show_host_android/cast/cast_timing.hpp"
#include "../apps/show_host_android/audio/pcm_ring.hpp"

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

Stereo marker(int64_t frame) {
    const auto value = static_cast<float>(frame + 1);
    return {value, -value};
}

void produce(PcmRing& ring, int frames = blockFrames) {
    auto* block = ring.writeBlock();
    const auto first = ring.produced();
    for (int i = 0; i < frames; ++i) block[i] = marker(first + i);
    ring.publish(frames);
}

void fill(PcmRing& ring, bool cast = true) {
    while (ring.canFill(cast)) produce(ring);
}

// The decoder does not run during a pull. Check both channels and the first
// sample after recovery, not just the number of frames the transport wanted.
int pull(PcmRing& ring, int frames) {
    std::array<Stereo, sampleRate / 5> out;
    expect(frames > 0 && frames <= int(out.size()), "unbounded PCM request");
    std::fill_n(out.data(), frames, Stereo{-1.f, 1.f});
    const auto start = ring.consumed();
    const int received = ring.copy(out.data(), frames, 1.f);
    ring.consume(received);
    for (int i = 0; i < frames; ++i) {
        const auto wanted = i < received ? marker(start + i) : Stereo{};
        expect(out[i].left == wanted.left && out[i].right == wanted.right,
               "lost, repeated or stale PCM sample");
    }
    expect(ring.consumed() == start + received, "silence advanced program time");
    return received;
}

void supply(int fps) {
    for (int gapMs : {100, 150, 200, 2500}) {
        CastTiming clock(fps);
        PcmRing ring;
        int64_t now = 0;
        for (int i = 0; i < 9; ++i) {
            now = clock.nextDeadlineNs();
            expect(clock.due(now), "missing steady tick");
            fill(ring);
            expect(pull(ring, clock.pcmFrames(sampleRate)) == sampleRate / fps, "short steady PCM");
        }
        fill(ring);
        now += gapMs * 1'000'000LL;
        expect(clock.due(now), "missing delayed tick");
        const auto frames = clock.pcmFrames(sampleRate);
        // 150 ms at 30 fps covers four complete slots, not four and a half.
        expect(frames == std::min(gapMs, 200) * fps / 1000 * (sampleRate / fps), "wrong debt");
        expect(pull(ring, frames) == frames, "full decoder ring could not cover the Cast debt");
        expect(!clock.due(now), "catch-up burst");
        for (int i = 0; i < 5 * fps; ++i) {
            fill(ring);
            expect(clock.due(clock.nextDeadlineNs()), "missing recovery tick");
            expect(pull(ring, clock.pcmFrames(sampleRate)) == sampleRate / fps, "short recovery");
            expect(ring.consumed() * 90'000 == clock.pts() * sampleRate +
                   (90'000 / fps) * sampleRate, "program drift after delay");
        }
    }
}

void wakeMargin(int fps) {
    PcmRing ring;
    const int tick = sampleRate / fps;
    const int debt = sampleRate / 5;
    fill(ring);
    // Leave a partial block behind. The producer then sleeps through two
    // ordinary pulls, the late wake and the entire compensation read.
    for (int i = 0; i < 5; ++i) {
        expect(pull(ring, tick) == tick, "first ticks");
        fill(ring);
    }
    for (int i = 0; i < 2; ++i) expect(pull(ring, tick) == tick, "wake margin");
    expect(ring.consumed() % PcmRing::capacity + debt > PcmRing::capacity,
           "compensation must exercise a wrapped read");
    expect(pull(ring, debt) == debt, "short wrapped read");
    fill(ring);
    expect(pull(ring, tick) == tick, "recovery after wrap");
}

void watermarks() {
    PcmRing ring;
    for (int i = 0; i < 5; ++i) produce(ring);
    expect(!ring.primed(), "premature startup");
    produce(ring);
    expect(ring.primed(), "startup waits for Cast reserve");
    fill(ring, false);
    expect(ring.produced() == 5760, "standby decoded past 120 ms");
    // Exercise AAudio-sized reads across the larger physical allocation.
    for (int i = 0; i < 200; ++i) {
        expect(pull(ring, 192) == 192, "local underflow");
        fill(ring, false);
        const auto queued = ring.produced() - ring.consumed();
        expect(queued <= 5760 && queued > 5760 - blockFrames, "local water changed");
    }
    ring.reset();
    fill(ring);
    expect(ring.produced() == PcmRing::castTarget && ring.primed(), "Cast target");
    ring.reset();
    expect(!ring.primed() && pull(ring, 800) == 0, "seek exposed old PCM");
    fill(ring, false);
    expect(ring.produced() == 5760, "return to local retained Cast target");
}

void starved(int fps) {
    PcmRing ring;
    CastTiming clock(fps);
    CastPcmStats stats;
    const int tick = sampleRate / fps;
    for (int i = 0; i < 6; ++i) produce(ring);
    const auto submit = [&](int64_t now) {
        expect(clock.due(now), "missing transport tick");
        const auto n = clock.pcmFrames(sampleRate);
        stats.record(n, pull(ring, n), false, false);
        expect(stats.requested * 90'000 == clock.pts() * sampleRate + 90'000 * tick,
               "transport stalled on missing PCM");
        expect(stats.received == ring.consumed(), "program counted silence as PCM");
    };
    submit(0);
    submit(200'000'000);
    submit(clock.nextDeadlineNs());
    expect(stats.received == 2880 && stats.requested == 9600 + 2 * tick, "shortage not measured");
    const auto missing = stats.requested - stats.received;
    for (int i = 0; i < 2 * fps; ++i) {
        fill(ring);
        submit(clock.nextDeadlineNs());
        expect(stats.requested - stats.received == missing, "recovery drift");
    }
    ring.reset();
    produce(ring, 73);
    const int tail = pull(ring, tick);
    expect(tail == 73, "partial EOS block");
    stats.record(tick, tail, false, true);
    stats.record(tick, 0, true, false);
    expect(stats.requested - stats.received == missing, "EOS or mute reported as a shortage");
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
    watermarks();
    for (int fps : {60, 30}) {
        for (int hz : {60, 90, 120}) cadence(fps, hz);
        offscreenCadence(fps);
        stalls(fps);
        supply(fps);
        wakeMargin(fps);
        starved(fps);
    }
}
