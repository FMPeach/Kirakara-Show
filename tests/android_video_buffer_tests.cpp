#include "../apps/show_host_android/media/video_buffer.hpp"
#include "../apps/show_host_android/media/cast_decode_health.hpp"
#include "../apps/show_host_android/cast/cast_timing.hpp"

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

struct Picture { int64_t pts; };

void pictureSelection() {
    const Picture queue[]{{100'000}, {116'667}, {133'333}, {200'000}};
    constexpr auto tolerance = VideoBuffer::toleranceUs;
    expect(videoFramesDue(queue, 0, 0, true) == 0, "empty queue produced a picture");
    expect(videoFramesDue(queue, 4, 0, false) == 0, "future picture rendered early");
    expect(videoFramesDue(queue, 4, 0, true) == 1, "non-zero first PTS stopped startup");
    expect(videoFramesDue(queue, 4, 116'666, false) == 2, "one microsecond cost a picture");
    expect(videoFramesDue(queue, 4, 116'667 - tolerance, false) == 2,
           "selection and coverage disagree at the tolerance boundary");
    expect(videoFramesDue(queue, 4, 116'666 - tolerance, false) == 1,
           "selected beyond the timestamp tolerance");
    expect(videoFramesDue(queue + 2, 2, 116'667, false) == 0,
           "unchanged cursor consumed a second picture");
    expect(videoFramesDue(queue, 4, 150'000, false) == 3, "late selection retained an old picture");
    expect(videoFramesDue(queue, 4, 500'000, false) == 4, "last picture was lost at EOS");
}

// Use the production selector and Cast PCM cursor, with a ready decoder queue.
// These simulate timestamp quantization, not decoder or Surface throughput.
void pictureCadence(int fps, int sourceRate, int sourceScale, int rounding, int expected) {
    CastTiming clock(fps);
    Picture queue[16];
    int count = 0, presented = 0, skipped = 0;
    int64_t next = 0, samples = 0, lastPts = -1;
    for (int i = 0; i < 600 * fps; ++i) {
        expect(clock.due(40'000'000'000'000 + int64_t(i) * 1'000'000'000 / fps),
               "missed a Cast slot during picture selection");
        while (count < 16) {
            auto pts = std::llround(double(next) * 1'000'000 * sourceScale / sourceRate);
            if (rounding == 1) pts += next % 2;
            if (rounding == 2) pts = std::llround(double(pts) / 1000) * 1000;
            queue[count++].pts = pts;
            ++next;
        }
        const auto cursor = std::llround(double(samples) * 1'000'000 / 48'000);
        const int due = videoFramesDue(queue, count, cursor, i == 0);
        if (due) {
            const auto pts = queue[due - 1].pts;
            expect(pts > lastPts && pts <= cursor + VideoBuffer::toleranceUs,
                   "picture selection repeated, reversed or exceeded tolerance");
            lastPts = pts;
            ++presented;
            skipped += due - 1;
            std::move(queue + due, queue + count, queue);
            count -= due;
        }
        expect(clock.pts() * 48'000 == samples * 90'000, "picture selection moved Cast PTS");
        samples += clock.pcmFrames(48'000);
    }
    if (presented != expected)
        std::fprintf(stderr, "source=%d/%d cast=%d rounding=%d: pictures=%d expected=%d\n",
                     sourceRate, sourceScale, fps, rounding, presented, expected);
    expect(presented == expected, "timestamp rounding reduced the picture rate");
    if (sourceRate == fps * sourceScale)
        expect(skipped == 0, "timestamp rounding discarded a source picture");
    expect(samples == 600 * 48'000, "picture selection changed PCM duration");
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
void castDecodePressure() {
    VideoBuffer shallow;
    shallow.append(0, 16'667);
    shallow.outputLimited = true;
    expect(!shallow.decide(100'000, 0, VideoPhase::playing, true).wait,
           "transient late frame stopped a shallow codec");
    const auto late = shallow.decide(136'667, 0, VideoPhase::playing, true);
    expect(late.wait && !late.acceptPosition, "shallow Cast ran ahead of the decoder");
    expect(!shallow.decide(136'667, 0, VideoPhase::playing, false).wait,
           "decoder pressure changed local playback");
    expect(!shallow.decide(136'667, 16'667, VideoPhase::playing, true).wait,
           "video tail stopped a longer audio track");
    VideoBuffer probe;
    probe.append(0, 16'667);
    expect(!probe.decide(75'000, 0, VideoPhase::playing, true, true).wait &&
            probe.decide(136'667, 0, VideoPhase::playing, true, true).wait,
           "full-rate probe did not bound lateness");
    expect(probe.decide(0, 0, VideoPhase::priming, true, true).wait,
           "probe bypassed normal refill");
    probe.waitingForBytes = true;
    expect(probe.decide(75'000, 0, VideoPhase::playing, true, true).wait,
           "probe masked real byte starvation");

    auto unhealthy = [](int speed, int stalls, int64_t duration, bool starved, bool suspended) {
        CastDecodeHealth health;
        for (int i = 0; i <= 250; ++i) {
            const int64_t now = i * 20'000LL;
            const auto pos = 3'000'000 + now * speed / 100;
            VideoBuffer buffer;
            buffer.append(pos, 16'667);
            buffer.waitingForBytes = starved;
            if (health.observe(now + (suspended && i > 100 ? 300'000 : 0),
                               pos, duration, buffer, i % 50 == 0 && i / 50 < stalls))
                return true;
        }
        return false;
    };
    expect(unhealthy(75, 6, 60'000'000, false, false), "missed repeated slow decode");
    expect(!unhealthy(100, 6, 60'000'000, false, false), "healthy decoder restarted");
    expect(!unhealthy(60, 1, 60'000'000, false, false), "one stall triggered restart");
    expect(!unhealthy(60, 6, 60'000'000, true, false), "network stall triggered restart");
    expect(!unhealthy(60, 6, 60'000'000, false, true), "suspension counted as codec pressure");
    expect(!unhealthy(60, 6, 8'000'000, false, false), "restarted during transition to next song");
}

void castDecodeRecovery() {
    const uint8_t pictures[]{0,0,0,1,0x01,0xa0,0,0,3,1,0,0,1,0x67};
    expect(disposableAvc(pictures, 10), "non-reference slice rejected");
    expect(!disposableAvc(pictures, 5) && !disposableAvc(pictures, sizeof pictures),
           "truncated/multi-NAL sample discarded");
    for (uint8_t code : {0x21, 0x41, 0x65, 0x67, 0x06}) {
        const uint8_t sample[]{0,0,0,1,code,0xa0};
        expect(!disposableAvc(sample, sizeof sample), "discarded reference/metadata");
    }
    CastDecodeHealth health;
    VideoBuffer wedged;
    wedged.append(2'000'000, 16'667);
    for (int i = 1; i <= 101; ++i) {
        expect(health.observe(i * 20'000LL, 2'000'000, 60'000'000, wedged, false, true) == (i == 101),
               "stuck decoder recovery deadline");
    }
    health.beginRecovery();
    auto tick = [&](int i, bool dry) {
        const auto now = i * 20'000LL;
        VideoBuffer window;
        window.append(now + 2'000'000, dry ? 16'667 : 120'000);
        return health.observe(now, now + 2'000'000, 100'000'000, window, dry);
    };
    for (int i = 1; i <= 1000; ++i)
        expect(!tick(i, i % 25 == 0), "rebuild loop during continuous load");
    expect(health.reduce(22'999'999) && !health.reduce(23'000'000), "full rate never retried");
    for (int i = 1001; i <= 1850; ++i) tick(i, false);
    tick(1851, true);
    expect(!health.reduce(37'020'000), "one late frame reactivated reduction after recovery");
    health.beginRecovery();
    tick(1852, true);
    health = {};
    expect(!health.reduce(37'050'000), "reduction survived discontinuity");
}
} // namespace

int main() {
    for (int fps : {60, 30})
        for (int rounding : {0, 1, 2}) pictureCadence(fps, fps, 1, rounding, 600 * fps);
    pictureCadence(60, 60'000, 1001, 0, 35'964);
    pictureCadence(60, 30, 1, 0, 18'000);
    pictureCadence(30, 60, 1, 0, 18'000);
    pictureCadence(60, 120, 1, 0, 36'000);
    pictureSelection();
    compareWindowsClocks();
    timedRefill();
    castDecodePressure();
    castDecodeRecovery();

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
