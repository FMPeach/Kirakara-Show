#include "../apps/show_host_android/media/video_buffer.hpp"

#include "../apps/show_host/stage/native_stage_program_clock.h"
#include "../apps/show_host/cast/cast_program_clock.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

using namespace kirakara::show::android;
using kirakara::show::host::NetworkRefill;

namespace {
void expect(bool ok, const char* message) {
    if (!ok) {
        std::fprintf(stderr, "%s\n", message);
        std::exit(1);
    }
}

// Drive the real Windows clocks with the same decoded timeline as Android.
// No platform decoder, audio device or simulated download speed is involved.
void compareWindowsClocks() {
    NativeStageProgramClock stage;
    CastProgramClock cast;
    NetworkRefill stageRefill, castRefill;
    NativeStageProgramClockInput local;
    CastProgramClockInput stream;
    local.has_video = stream.has_video = true;
    local.has_audio_clock = stream.has_audio_clock = true;
    local.end_on_audio_eof = stream.end_on_audio_eof = true;
    local.playback_requested = stream.playback_requested = true;
    local.video_buffer.availability = MfD3D11VideoAvailability::ready;
    stream.video_buffer.availability = CastVideoBufferAvailability::ready;

    auto step = [&](int64_t cursor, int64_t end, bool bytes,
                    VideoPhase stagePhase, VideoPhase castPhase) {
        VideoBuffer image;
        image.append(0, end);
        image.waitingForBytes = bytes;
        stream.video_buffer.waiting_for_bytes = bytes;
        local.video_buffer.frame_count = stream.video_buffer.frame_count = image.frames;
        local.video_buffer.end_seconds = stream.video_buffer.end_seconds = end / 1e6;
        local.video_buffer.source_buffering_state = bytes
            ? MfD3D11VideoSourceBufferingState::waiting_for_bytes
            : MfD3D11VideoSourceBufferingState::not_buffering;
        local.audio_position_seconds = stream.audio_position_seconds = cursor / 1e6;
        const auto localPoint = std::llround(stage.position_seconds() * 1e6);
        const auto castPoint = std::llround(cast.position_seconds() * 1e6);
        const auto a = stage.update(local);
        const auto b = cast.update(stream);
        auto compare = [&](bool casting, VideoPhase phase, int64_t anchor, bool playing, double time) {
            const auto candidate = phase == VideoPhase::playing ? std::max(cursor, anchor) : anchor;
            const auto decision = image.playback(candidate, 0, phase, casting,
                casting ? castRefill : stageRefill, local.monotonic_seconds, false);
            expect(decision.wait == !playing, casting ? "Cast gate mismatch" : "Stage gate mismatch");
            expect((decision.acceptPosition ? candidate : anchor) == std::llround(time * 1e6),
                   casting ? "Cast anchor mismatch" : "Stage anchor mismatch");
        };
        compare(false, stagePhase, localPoint, a.state == NativeStageProgramClockState::playing,
                a.position_seconds);
        compare(true, castPhase, castPoint, b.state == CastProgramClockState::playing,
                b.position_seconds);
    };

    using enum VideoPhase;
    step(0, 45'000, false, priming, priming);
    step(0, 165'000, true, priming, priming);          // read-ahead alone is safe
    step(100'000, 120'000, true, playing, playing);   // only Cast stops
    step(145'000, 120'000, false, playing, priming);  // Stage drops a late picture
    step(160'000, 120'000, true, playing, priming);   // now Stage must stop, too
    stage.pause_at(stage.position_seconds(), 1.);
    cast.pause_at(cast.position_seconds(), 1.);
    stageRefill.cancel();
    castRefill.cancel();
    local.monotonic_seconds = stream.monotonic_seconds = 1.;
    step(160'000, 175'000, true, priming, resuming);  // interrupted refill vs safe Cast resume
    step(165'000, 330'000, true, priming, playing);
    step(300'000, 365'000, false, playing, playing);
    stage.pause_at(stage.position_seconds(), 2.);
    cast.pause_at(cast.position_seconds(), 2.);
    local.monotonic_seconds = stream.monotonic_seconds = 2.;
    step(300'000, 365'000, false, resuming, resuming);
    step(410'000, 365'000, true, playing, playing);   // neither advances into a hole
    local.monotonic_seconds = stream.monotonic_seconds = 3.;
    step(420'000, 405'000, true, priming, priming);   // 105 ms releases Stage only
    step(430'000, 600'000, true, playing, priming);
    stage.discontinuity(0, 3.);
    cast.discontinuity(0, 3.);
    stageRefill = castRefill = {};
    step(0, 165'000, false, priming, priming);
}

void timedRefill() {
    NativeStageProgramClock stage;
    CastProgramClock cast;
    NativeStageProgramClockInput local;
    CastProgramClockInput stream;
    NetworkRefill stageRefill, castRefill;
    local.has_video = stream.has_video = true;
    local.has_audio_clock = stream.has_audio_clock = true;
    local.end_on_audio_eof = stream.end_on_audio_eof = true;
    local.playback_requested = stream.playback_requested = true;
    local.video_buffer.availability = MfD3D11VideoAvailability::ready;
    stream.video_buffer.availability = CastVideoBufferAvailability::ready;
    bool running = false;
    auto tick = [&](double now, int64_t end, bool bytes, bool play,
                    bool complete = false, int64_t duration = 0) {
        // Each stall misses the candidate. The last accepted audio position
        // stays zero, even if the decoder refills before the timer expires.
        const int64_t cursor = running ? 500'000 : 0;
        VideoBuffer image;
        image.append(0, end);
        image.waitingForBytes = bytes;
        const auto phase = running ? VideoPhase::playing : VideoPhase::priming;
        for (bool casting : {false, true}) {
            auto& gate = casting ? castRefill : stageRefill;
            const auto decision = image.playback(cursor, duration, phase, casting, gate, now, complete);
            expect(decision.wait != play, "Android refill timing mismatch");
        }
        local.monotonic_seconds = stream.monotonic_seconds = now;
        local.audio_position_seconds = stream.audio_position_seconds = cursor / 1e6;
        local.video_buffer.frame_count = stream.video_buffer.frame_count = 1;
        local.video_buffer.end_seconds = stream.video_buffer.end_seconds = end / 1e6;
        local.video_buffer.source_duration_seconds = stream.video_buffer.source_duration_seconds =
            duration / 1e6;
        local.video_buffer.cache_complete = stream.video_buffer.cache_complete = complete;
        local.video_buffer.source_buffering_state = bytes
            ? MfD3D11VideoSourceBufferingState::waiting_for_bytes
            : MfD3D11VideoSourceBufferingState::not_buffering;
        stream.video_buffer.waiting_for_bytes = bytes;
        const auto a = stage.update(local);
        const auto b = cast.update(stream);
        expect((a.state == NativeStageProgramClockState::playing) == play &&
               (b.state == CastProgramClockState::playing) == play,
               "Windows refill timing mismatch");
        expect(a.position_seconds == 0 && b.position_seconds == 0, "stall moved the clock");
        expect(a.request_audio_play == play && b.request_audio_play == play &&
               a.request_audio_pause == running && b.request_audio_pause == running,
               "audio commands repeated while waiting");
        running = play;
    };
    tick(0, 200'000, true, true);           // startup, already reading ahead
    tick(1, 200'000, true, false);
    tick(1.999, 200'000, false, false);
    tick(2, 200'000, false, true);
    tick(11, 200'000, true, false);         // 9 s after recovery
    tick(12.999, 200'000, false, false);
    tick(13, 200'000, false, true);
    tick(24, 200'000, true, false);         // one second again
    tick(25, 200'000, true, true);
    tick(26, 200'000, true, false);
    tick(28, 30'000, false, false);         // deadline alone is insufficient
    tick(28.1, 200'000, false, true);
    tick(29, 200'000, true, false);
    tick(29.1, 30'000, false, false, true); // download complete, decoder still late
    tick(29.2, 200'000, false, true, true);
    tick(30, 200'000, true, false);
    tick(30.1, 30'000, false, true, false, 30'000); // declared tail
    tick(31, 200'000, true, false);
    stage.discontinuity(0, 31.1);
    cast.discontinuity(0, 31.1);
    stageRefill = castRefill = {};
    tick(31.1, 200'000, false, true);
    tick(31.2, 200'000, true, false);
    tick(32.2, 200'000, false, true);       // no repeat penalty after seek
}
} // namespace

int main() {
    compareWindowsClocks();
    timedRefill();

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
