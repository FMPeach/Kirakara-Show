#include "../apps/show_host_shared/playback.hpp"

#include <cstdlib>
#include <iostream>
#include <limits>

namespace {

using namespace kirakara::show::host;

void expect(bool value, const char* message) {
    if (value) return;
    std::cerr << message << '\n';
    std::exit(1);
}

struct Media {
    bool playing{};
    double position{};
    int volume{}, key{};

    void play() { playing = true; }
    void pause() { playing = false; }
    void seek(double seconds) { position = seconds; }
    void set_volume(int value) { volume = value; }
    void set_key(int value) { key = value; }
    double duration() const { return 20.0; }
    bool ended() const { return position >= duration(); }
};

void test_transport() {
    Playback<Media> playback;
    playback.play();
    playback.pause();
    playback.replay();
    playback.seek(3);
    expect(playback.current_state() == State::idle && playback.instance == 0 &&
        playback.discontinuity == 0, "commands without media changed the timeline");

    playback.set_volume(43);
    playback.set_key(-3);
    auto first = std::make_shared<Media>();
    playback.replace(first);
    expect(playback.state == State::paused && first->volume == 43 && first->key == -3,
        "replacement did not start paused with the requested volume and key");
    expect(playback.instance == 1 && playback.discontinuity == 1,
        "first program did not start a new timeline");

    playback.play();
    expect(first->playing && playback.current_state() == State::playing, "play failed");
    playback.pause();
    expect(!first->playing && playback.current_state() == State::paused, "pause failed");
    playback.play();
    expect(playback.instance == 1 && playback.discontinuity == 1,
        "pause/resume reset the program");
    playback.seek(7.5);
    playback.seek(std::numeric_limits<double>::quiet_NaN());
    expect(first->position == 7.5 && playback.discontinuity == 2,
        "seek failed or invalid seek changed the timeline");
    playback.set_offset(0.125);
    expect(playback.offset == 0.125 && playback.discontinuity == 3 &&
        playback.instance == 1, "seek or offset replaced the program");

    playback.replay();
    expect(first->playing && first->position == 0 && playback.instance == 2 &&
        playback.discontinuity == 4, "replay did not restart the timeline exactly once");
    playback.seek(25);
    expect(first->position == 20 && playback.current_state() == State::stopped &&
        !first->playing, "end of media did not stop playback");
    playback.play();
    expect(first->position == 0 && first->playing && playback.discontinuity == 6,
        "play after EOS did not rewind");

    auto second = std::make_shared<Media>();
    playback.replace(second);
    expect(!first->playing && playback.media == second && playback.instance == 3 &&
        playback.discontinuity == 7, "replacement kept the old program active");
}

void test_request_lifetime() {
    Playback<Media> playback;
    // Host reserves a generation before it releases its lock to load a program.
    const auto request = ++playback.generation;
    playback.replace(std::make_shared<Media>());
    playback.play();
    playback.seek(2);
    playback.pause();
    playback.replay();
    expect(playback.generation == request, "transport invalidated a load request");

    const auto pending = ++playback.generation;
    auto old = playback.media;
    playback.stop();
    expect(playback.generation == pending + 1 && !playback.media && !old->playing &&
        playback.current_state() == State::stopped, "stop did not invalidate pending load");
    playback.stop();
    expect(playback.generation == pending + 2, "stop without media did not cancel pending work");
}

}  // namespace

int main() {
    test_transport();
    test_request_lifetime();
}
