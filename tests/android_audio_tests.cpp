#include "../apps/show_host_android/audio/audio.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <unistd.h>

using namespace kirakara::show::android;
using namespace std::chrono_literals;

namespace {

void expect(bool pass, const char* label) {
    if (!pass) {
        std::fprintf(stderr, "FAIL: %s\n", label);
        std::exit(1);
    }
}

AudioSources sources() {
    AudioSources result;
    result[0] = std::make_unique<Source>();
    result[1] = std::make_unique<Source>();
    expect(result[0]->open("tone.m4a", "audio/"), "44.1 kHz AAC");
    expect(result[1]->open("short.m4a", "audio/"), "48 kHz AAC");
    return result;
}

template<class F>
bool waitUntil(F fn) {
    for (int i = 0; i < 350; ++i) {
        if (fn()) return true;
        std::this_thread::sleep_for(10ms);
    }
    return false;
}

void pitch() {
    Mixer mixer(sources());
    Stereo pcm[blockFrames];
    for (int key : {0, -6, -3, 3, 6, 0}) {
        float previous{};
        int crossings{};
        for (int n = 0; n < 70; ++n) {
            expect(mixer.read(pcm, blockFrames, n * blockFrames, 0, key), "decode/pitch");
            if (n < 20) continue;
            for (const auto& frame : pcm) {
                expect(std::isfinite(frame.left) && std::isfinite(frame.right), "finite PCM");
                if (frame.left >= 0 && previous < 0) ++crossings;
                previous = frame.left;
            }
        }
        std::printf("key=%d pitch=%d Hz\n", key, crossings * 2);
        expect(std::abs(crossings * 2 - 440 * std::exp2(key / 12.)) < 12., "pitch frequency");
    }
    expect(mixer.read(pcm, blockFrames, sampleRate / 2, 1, 0), "change track");
    expect(std::any_of(std::begin(pcm), std::end(pcm), [](Stereo s) { return std::abs(s.left) > .02; }),
        "track present");
    expect(mixer.read(pcm, blockFrames, 2 * sampleRate, 1, 0), "audio tail");
    expect(std::all_of(std::begin(pcm), std::end(pcm), [](Stereo s) { return s.left == 0; }),
        "short track must supply silence");
}

void device(bool video) {
    Audio audio(sources(), video ? 1 : 0, 2 * sampleRate, video);
    expect(waitUntil([&] { return audio.clock().ready; }), "primed");
    expect(audio.clock().frames == 0, "no audio before ready");
    audio.running(true);
    expect(waitUntil([&] { return audio.clock().frames > sampleRate / 4; }), "device progresses");
    audio.running(false);
    std::this_thread::sleep_for(50ms);
    const auto paused = audio.clock();
    std::printf("paused=%lld underruns=%u\n", (long long)paused.frames, audio.underruns());
    std::this_thread::sleep_for(110ms);
    expect(audio.clock().frames == paused.frames && !paused.ended, "pause");
    audio.seek(0);
    expect(waitUntil([&] { return audio.clock().ready && audio.clock().frames == 0; }), "seek to zero");
    expect(!audio.track(2) && audio.track(video ? 1 : 0), "track API");
    audio.key(3);
    audio.running(true);
    expect(waitUntil([&] { return audio.clock().ended; }), "EOS");
    const auto final = audio.clock();
    std::printf("videoMaster=%d ended=%lld measured=%d underruns=%u\n",
        video, (long long)final.frames, final.measured, audio.underruns());
    expect(final.frames == 2 * sampleRate && !final.failed, "drained at master duration");
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 2) expect(chdir(argv[1]) == 0, "fixture path");
    pitch();
    device(false);
    device(true);
}
