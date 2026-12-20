#include "../apps/show_host/host/host_data.h"
#include "hud_test_image.h"
#include "../apps/show_host/overlay/host_hud_blitter.h"
#include "../apps/show_host/overlay/host_hud_svg_icons.h"
#include <algorithm>
#include <cstdlib>
#include <cmath>
#include <iostream>
#include <filesystem>

namespace {
void expect(bool value, const char* message) {
    if (value) return;
    std::cerr << "FAIL: " << message << '\n'; std::exit(EXIT_FAILURE);
}
std::vector<std::uint8_t> read_card(const HostHudFrame& card, void* device) {
    kirakara::show::win32::D3D11TextureSurface copy;
    expect(copy.resize_on_device(device, card.width, card.height), "card readback target");
    Microsoft::WRL::ComPtr<ID3D11DeviceContext> context;
    static_cast<ID3D11Device*>(device)->GetImmediateContext(&context);
    context->CopyResource(static_cast<ID3D11Texture2D*>(copy.native_texture()),
        static_cast<ID3D11Texture2D*>(card.texture));
    return copy.read_rgba8();
}
void save_card(const std::filesystem::path& path, const HostHudFrame& card, void* device) {
    using Microsoft::WRL::ComPtr;
    kirakara::show::win32::D3D11TextureSurface capture;
    expect(capture.resize_on_device(device, card.width, card.height), "snapshot surface");
    ComPtr<ID3D11DeviceContext> context;
    static_cast<ID3D11Device*>(device)->GetImmediateContext(&context);
    context->CopyResource(static_cast<ID3D11Texture2D*>(capture.native_texture()),
        static_cast<ID3D11Texture2D*>(card.texture));
    std::vector<BYTE> pixels(static_cast<std::size_t>(card.width) * card.height * 4);
    expect(capture.read_bgra8_into(pixels.data()), "snapshot readback");
    for (std::size_t i = 0; i < pixels.size(); i += 4) if (pixels[i + 3]) {
        for (int c = 0; c < 3; ++c) pixels[i + c] = static_cast<BYTE>(std::min(255U,
            static_cast<unsigned>(pixels[i + c]) * 255U / pixels[i + 3]));
    }
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    expect(SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))
        && SUCCEEDED(factory->CreateStream(&stream))
        && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))
        && SUCCEEDED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder))
        && SUCCEEDED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))
        && SUCCEEDED(encoder->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr))
        && SUCCEEDED(frame->SetSize(card.width, card.height)) && SUCCEEDED(frame->SetPixelFormat(&format))
        && SUCCEEDED(frame->WritePixels(card.height, card.width * 4, static_cast<UINT>(pixels.size()), pixels.data()))
        && SUCCEEDED(frame->Commit()) && SUCCEEDED(encoder->Commit()), "write HUD snapshot");
}
}
int main(int argc, char** argv) {
    expect(SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED)), "COM");
    {
        auto image = make_hud_test_image();
        expect(image && image->valid(), "bounded PNG fixture");
        kirakara::show::win32::D3D11TextureSurface device;
        expect(device.resize(16, 16), "device");
        {
            HostHudSvgIcons icons;
            device.begin_draw();
            for (const auto icon : {HostHudIcon::wifi, HostHudIcon::phone, HostHudIcon::ethernet,
                    HostHudIcon::play, HostHudIcon::pause, HostHudIcon::replay, HostHudIcon::skip,
                    HostHudIcon::vocal, HostHudIcon::accompaniment,
                    HostHudIcon::volume_up, HostHudIcon::volume_down})
                expect(icons.draw(device.native_render_target(), icon, 0, 0, 12), "Lucide SVG supported");
            expect(device.end_draw(), "SVG draw batch");
        }
        HostHudState state; state.options.qr_enabled = true; state.network_name = L"示例 Wi-Fi"; state.network_wifi = true;
        HostHudRenderer renderer;
        auto frame = renderer.render(device.native_d3d_device(), 1920, 1080, &state, image, true);
        expect(frame.visible && frame.width == 500 && frame.height == 244
            && frame.x == 1370 && frame.y == 40, "1080p card geometry");
        const auto qr_pixels = read_card(frame, device.native_d3d_device());
        const auto white = [&](int x, int y) {
            const auto i = (y * 500 + x) * 4;
            return qr_pixels[i] == 255 && qr_pixels[i + 1] == 255
                && qr_pixels[i + 2] == 255 && qr_pixels[i + 3] == 255;
        };
        expect(!white(33, 100) && !white(35, 35) && white(122, 34),
            "no extra white border and rounded PNG corners");
        expect(!white(122, 33) && white(122, 34) && white(122, 209) && !white(122, 210),
            "slightly enlarged white block preserves its center");
        const auto base = (225 * 500 + 300) * 4;
        const auto above_network_bottom = (199 * 500 + 360) * 4;
        const auto below_network_bottom = (211 * 500 + 360) * 4;
        expect(qr_pixels[above_network_bottom] != qr_pixels[base]
            && std::equal(qr_pixels.begin() + below_network_bottom,
                qr_pixels.begin() + below_network_bottom + 4, qr_pixels.begin() + base),
            "right-column text, icons and network card retain their group alignment");
        for (int y = 4; y < 29; ++y) for (int x = 4; x < 29; ++x) {
            const auto px = 34 + static_cast<int>((x + .5F) * 176 / 33);
            const auto py = 34 + static_cast<int>((y + .5F) * 176 / 33);
            const auto i = (py * 500 + px) * 4;
            const auto expected = (x + y) % 2 ? 0 : 255;
            expect(qr_pixels[i] == expected && qr_pixels[i + 1] == expected
                && qr_pixels[i + 2] == expected && qr_pixels[i + 3] == 255,
                "rounded clipping preserves every QR body module");
        }
        if (argc > 1) {
            std::filesystem::create_directories(argv[1]);
            save_card(std::filesystem::path(argv[1]) / "qr-card.png", frame, device.native_d3d_device());
        }
        for (int i = 0; i < 100; ++i) renderer.render(device.native_d3d_device(), 1920, 1080, &state, image, true);
        expect(renderer.rasterizations() == 1, "static card cached");
        expect(!renderer.render(device.native_d3d_device(), 1920, 1080, &state, image, false).visible,
            "no usable LAN hides entire card");
        expect(renderer.render(device.native_d3d_device(), 1920, 1080, &state, image, true).visible
            && renderer.rasterizations() == 1, "LAN recovery reuses cached card");
        state.options.qr_enabled = false;
        expect(!renderer.render(device.native_d3d_device(), 1920, 1080, &state, image, true).visible,
            "manual QR switch");
        state.options.qr_enabled = true;
        {
            kirakara::show::win32::D3D11TextureSurface target;
            expect(target.resize_on_device(device.native_d3d_device(), 640, 360), "Cast C target");
            target.begin_draw(); target.clear({.15F, .25F, .35F, 1});
            expect(target.end_draw(), "clean C frame");
            const auto original = target.read_rgba8();
            auto card = renderer.render(device.native_d3d_device(), 640, 360, &state, image, true);
            HostHudRetainedBgraLayer layer;
            layer.set_program({.clear_color={.15F,.25F,.35F,1}},nullptr);
            bool changed{};
            expect(layer.apply(target.native_render_target(), {card, {}}, true, changed) && changed,
                "Cast C draws cached card over clean base");
            expect(target.read_rgba8() != original, "card pixels visible in C");
            for (int i = 0; i < 100; ++i) {
                layer.set_program({.clear_color={.15F,.25F,.35F,1}},nullptr);
                expect(layer.apply(target.native_render_target(), {card, {}}, false, changed)
                    && !changed, "same empty program and static C card skip all drawing");
            }
            expect(layer.program_updates() == 1, "one retained background identity, no underlay copies");
            const auto full_opacity = target.read_rgba8();
            card.opacity = .5F;
            expect(layer.apply(target.native_render_target(), {card, {}}, false, changed) && changed
                && target.read_rgba8() != full_opacity && layer.program_updates() == 1,
                "Cast C fades against its original bounded underlay without recapture");
            expect(layer.apply(target.native_render_target(), {card, {}}, false, changed) && !changed,
                "constant partial opacity remains static");
            expect(layer.apply(target.native_render_target(), {}, false, changed) && changed,
                "offline removes card from held frame");
            expect(target.read_rgba8() == original, "C restores exact underlying program pixels");
        }
        {
            using kirakara::show::win32::D3D11TextureSurface;
            auto* gpu = device.native_d3d_device();
            D3D11TextureSurface target;
            expect(target.resize_on_device(gpu, 640, 360), "combined C target");
            target.begin_draw(); target.clear({.15F, .25F, .35F, 1});
            expect(target.end_draw(), "clean two-tile frame");
            const auto original = target.read_rgba8();
            HostHudRenderer anchor;
            HostHudActionRenderer actions;
            HostHudRetainedBgraLayer layer;
            layer.set_program({.clear_color={.15F,.25F,.35F,1}},nullptr);
            HostHudState content;
            content.options = {true, true, false};
            content.current = {L"当前播放", L"演唱者"};
            content.queue.resize(4, {L"下一首", L"演唱者"});
            HostHudPresentation phase{false, 0, 1, 1, true};
            const HostHudActionAppearance pause{HostHudAction::pause, 1};
            const auto get_layers = [&](bool lan) {
                HostHudLayers result;
                result.card = anchor.render(gpu, 640, 360, &content, image, lan, phase);
                result.action = actions.render(gpu, 640, 360, result.card, pause);
                return result;
            };
            bool changed{};
            auto layers = get_layers(true);
            const auto qr_action_y = layers.action.y;
            const auto action_texture = layers.action.texture;
            expect(layers.card.layout_ready && layers.action.visible
                    && layers.action.x + layers.action.width == layers.card.x + layers.card.width,
                "action right-aligns to the live QR");
            expect(layer.apply(target.native_render_target(), layers, true, changed)
                && changed && layer.program_updates() == 1, "C retains one clean background for both tiles");
            const auto qr_and_pause = target.read_rgba8();

            phase.queue_visible = true; phase.monotonic_seconds = 2;
            layers = get_layers(true);
            phase.monotonic_seconds = 2.075; layers = get_layers(true);
            expect(layers.card.opacity < .6F && layers.action.y == qr_action_y,
                "action stays under the outgoing QR until the scene changes");
            phase.monotonic_seconds = 2.15; layers = get_layers(true);
            expect(layers.card.layout_ready && !layers.card.visible
                && layers.card.height == 152 && layers.action.y != qr_action_y,
                "zero-alpha incoming list is still the placement anchor");
            phase.monotonic_seconds = 2.31; layers = get_layers(true);
            expect(layers.card.visible && layers.action.texture == action_texture
                && actions.rasterizations() == 1, "scene change reuses immutable action pixels");
            expect(layer.apply(target.native_render_target(), layers, false, changed) && changed,
                "C switches to the list without capturing old action pixels");
            const auto list_action_y = layers.action.y;
            content.queue.pop_back();
            phase.monotonic_seconds = 3; layers = get_layers(true);
            expect(layers.card.animating && layers.action.y < list_action_y,
                "shorter list moves the action once at the start of the row blend");
            expect(layer.apply(target.native_render_target(), layers, false, changed) && changed,
                "C handles shorter list crossing the old action bounds");
            content.queue.push_back({L"另一首", L"演唱者"});
            phase.monotonic_seconds = 3.2; layers = get_layers(true);
            expect(layers.action.y == list_action_y && layers.action.opacity == 1,
                "growing the list does not reset the action opacity");
            expect(layer.apply(target.native_render_target(), layers, false, changed) && changed,
                "C handles the old action region becoming list pixels");
            phase.queue_visible = false;
            phase.monotonic_seconds = 4; static_cast<void>(get_layers(true));
            phase.monotonic_seconds = 4.31; layers = get_layers(true);
            expect(layers.action.y == qr_action_y && layer.apply(
                    target.native_render_target(), layers, false, changed)
                && target.read_rgba8() == qr_and_pause, "C returns to exact QR plus action pixels");
            layers = get_layers(false);
            expect(!layers.card.visible && layers.action.visible
                && layers.action.y == 13, "offline action falls back to the upper corner");
            expect(layer.apply(target.native_render_target(), layers, false, changed) && changed,
                "offline removes only the QR");
            const auto underlay_count = layer.program_updates();
            layers.action.opacity = .5F;
            expect(layer.apply(target.native_render_target(), layers, false, changed) && changed
                && layer.program_updates() == underlay_count, "fade retains the same program and video");
            expect(layer.apply(target.native_render_target(), {}, false, changed) && changed
                && target.read_rgba8() == original, "both old C regions restore pixel-exactly");
            expect(actions.rasterizations() == 1, "moves, rows and disconnect never rerasterize pause");

            for (const auto size : {std::pair{1280U, 720U}, {1920U, 1080U}, {3840U, 2160U}}) {
                const auto square = actions.render(gpu, size.first, size.second, {}, pause);
                expect(square.visible && square.width == square.height
                    && square.width == static_cast<std::uint32_t>(
                        std::ceil(128 * host_hud_scale(size.first, size.second))),
                    "action tiles scale with the existing HUD");
            }
            const auto play = actions.render(gpu, 1920, 1080, {}, {HostHudAction::play, 1});
            const auto pause_card = actions.render(gpu, 1920, 1080, {}, pause);
            const auto replay = actions.render(gpu, 1920, 1080, {}, {HostHudAction::replay, 1});
            const auto skip = actions.render(gpu, 1920, 1080, {}, {HostHudAction::skip, 1});
            expect(play.visible && pause_card.visible && replay.visible && skip.visible
                && play.texture != pause_card.texture && replay.texture != skip.texture,
                "all four actions have cached, distinct tiles");
            if (argc > 1) {
                const std::filesystem::path path(argv[1]);
                save_card(path / "action-play.png", play, gpu);
                save_card(path / "action-pause.png", pause_card, gpu);
                save_card(path / "action-replay.png", replay, gpu);
                save_card(path / "action-skip.png", skip, gpu);
            }
            const auto draws = actions.rasterizations();
            const std::pair<HostHudAction, const char*> audio_tiles[]{
                {HostHudAction::vocal, "action-vocal.png"},
                {HostHudAction::accompaniment, "action-accompaniment.png"},
                {HostHudAction::volume_up, "action-volume-up.png"},
                {HostHudAction::volume_down, "action-volume-down.png"},
                {HostHudAction::pitch_up, "action-pitch-up.png"},
                {HostHudAction::pitch_down, "action-pitch-down.png"},
            };
            std::vector<void*> audio_textures;
            for (const auto& [kind, file] : audio_tiles) {
                const auto tile = actions.render(gpu, 1920, 1080, {}, {kind, 1});
                expect(tile.visible && tile.texture != pause_card.texture
                    && std::find(audio_textures.begin(), audio_textures.end(), tile.texture)
                        == audio_textures.end(), "each audio action owns its own tiny texture");
                audio_textures.push_back(tile.texture);
                expect(actions.render(gpu, 1920, 1080, {}, {kind, .5F}).texture == tile.texture,
                    "audio action fades without rasterizing");
                if (argc > 1) save_card(std::filesystem::path(argv[1]) / file, tile, gpu);
            }
            expect(actions.rasterizations() == draws + std::size(audio_tiles),
                "each audio action rasterizes once");
            expect(actions.render(gpu, 1920, 1080, {}, pause).texture == pause_card.texture,
                "return to pause reuses original texture");
            std::vector<std::uint8_t> previous_symbol;
            for (const auto kind : {HostHudAction::pitch_up, HostHudAction::pitch_down}) {
                const auto tile = actions.render(gpu, 1920, 1080, {}, {kind, 1});
                const auto pixels = read_card(tile, gpu);
                std::vector<std::uint8_t> symbol;
                std::size_t ink{};
                for (std::uint32_t y = 8; y < 74; ++y) for (std::uint32_t x = 8; x < 120; ++x) {
                    const auto i = (y * tile.width + x) * 4;
                    const bool cyan = pixels[i] < 80 && pixels[i + 1] > 100 && pixels[i + 2] > 100;
                    symbol.push_back(cyan);
                    ink += cyan;
                }
                expect(ink > 40, "pitch tile includes a visible musical symbol above the label");
                if (!previous_symbol.empty()) expect(symbol != previous_symbol,
                    "sharp and flat have different musical-symbol pixels");
                previous_symbol = std::move(symbol);
            }
            const auto pitch_draws = actions.rasterizations();
            for (int i = 0; i < 1000; ++i) {
                const auto kind = i % 2 ? HostHudAction::pitch_up : HostHudAction::pitch_down;
                expect(actions.render(gpu, 1920, 1080, {}, {kind, .5F}).visible,
                    "repeated pitch requests reuse their static tiles");
            }
            expect(actions.rasterizations() == pitch_draws,
                "rapid pitch changes create no extra glyph or bitmap work");
            const auto wait_tile = [&](std::uint64_t rate) {
                return actions.render(gpu, 1920, 1080, {},
                    {HostHudAction::buffering, 1, false, 0, rate});
            };
            const auto stalled = wait_tile(0);
            expect(stalled.visible && stalled.same_bounds(pause_card), "zero rate uses the same HUD slot");
            const auto zero_pixels = read_card(stalled, gpu);
            if (argc > 1) save_card(std::filesystem::path(argv[1]) / "buffering-zero.png", stalled, gpu);
            const auto slow = wait_tile(326 * 1024);
            expect(slow.visible && slow.revision != stalled.revision && read_card(slow, gpu) != zero_pixels,
                "speed changes update the waiting tile pixels");
            for (int i = 0; i < 1000; ++i) {
                expect(wait_tile(326 * 1024 + i).same_pixels(slow),
                    "same displayed speed uses cached pixels");
            }
            expect(actions.rasterizations() == pitch_draws + 2,
                "one rasterization per distinct wait label");
            if (argc > 1) save_card(std::filesystem::path(argv[1]) / "buffering.png", slow, gpu);
            HostHudActionRenderer scaled_pitch;
            for (const auto size : {std::pair{3840U, 2160U}, {1280U, 720U},
                    {960U, 540U}, {1024U, 576U}, {640U, 360U}}) {
                for (const auto kind : {HostHudAction::pitch_up, HostHudAction::pitch_down}) {
                    const auto tile = scaled_pitch.render(gpu, size.first, size.second, {}, {kind, 1});
                    expect(tile.visible && tile.width == tile.height
                        && tile.x + tile.width <= size.first && tile.y + tile.height <= size.second,
                        "pitch tiles use the shared output scaling and bounds");
                    expect(scaled_pitch.render(gpu, size.first, size.second, {}, {kind, .5F}).texture
                        == tile.texture, "scaled pitch tile remains cached while fading");
                }
            }
        }
        for (const auto& size : {std::pair{3840U, 2160U}, {1280U, 720U}, {960U, 540U}, {1024U, 576U}, {640U, 360U}}) {
            const auto& scaled = renderer.render(device.native_d3d_device(), size.first, size.second, &state, image, true);
            expect(scaled.visible && scaled.x + scaled.width <= size.first
                && scaled.y + scaled.height <= size.second, "bounded output scaling");
            const auto pixels = read_card(scaled, device.native_d3d_device());
            const auto scale = std::min(size.first / 1920.0F, size.second / 1080.0F);
            const auto side = std::round(176 * scale);
            const auto module = side / 33;
            const auto left = std::round(122 * scale - side / 2);
            const auto top = left;
            for (int y = 4; y < 29; ++y) for (int x = 4; x < 29; ++x) {
                const auto px = static_cast<std::size_t>(left + (x + .5F) * module);
                const auto py = static_cast<std::size_t>(top + (y + .5F) * module);
                const auto i = (py * scaled.width + px) * 4;
                expect(pixels[i] == ((x + y) % 2 ? 0 : 255) && pixels[i + 3] == 255,
                    "scaled QR keeps all body modules inside its rounded clip");
            }
        }
        auto corrupt = std::make_shared<HostHudQrImage>(*image); corrupt->pixel_size = 165;
        expect(!renderer.render(device.native_d3d_device(), 1920, 1080, &state, corrupt, true).visible,
            "decoded dimensions must match metadata");
        const auto failed_draws = renderer.rasterizations();
        for (int i = 0; i < 100; ++i) expect(!renderer.render(device.native_d3d_device(), 1920, 1080, &state, corrupt, true).visible,
            "invalid image never exposes stale pixels");
        expect(renderer.rasterizations() == failed_draws, "invalid revision does not spin");
        HostHudPresentation queue_phase{true, 1};
        state.current = {L"正在播放的歌曲", L"当前歌手"};
        state.queue = {{L"第一首超长歌名 第一首超长歌名 第一首超长歌名", L"歌手"},
            {L"第二首", L""}, {L"第三首", L"歌手"}, {L"第四首", L"歌手"}};
        for (const bool qr_enabled : {false, true}) for (const bool queue_enabled : {false, true}) {
            state.options = {qr_enabled, queue_enabled, false};
            expect(renderer.render(device.native_d3d_device(), 1920, 1080, &state, image, true, queue_phase).visible
                == (qr_enabled || queue_enabled), "independent switch combinations");
            expect(renderer.render(device.native_d3d_device(), 1920, 1080, &state, image, false, queue_phase).visible
                == queue_enabled, "offline only gates QR, not queue");
        }
        state.options = {false, true, false};
        const auto five_rows = renderer.render(device.native_d3d_device(), 1920, 1080, &state, {}, false, queue_phase);
        expect(five_rows.visible && five_rows.height == 455, "current plus four upcoming without QR or network");
        const auto text_draws = renderer.rasterizations();
        if (argc > 1) save_card(std::filesystem::path(argv[1]) / "queue-card.png",
            renderer.render(device.native_d3d_device(), 1920, 1080, &state, {}, false, queue_phase),
            device.native_d3d_device());
        for (int i = 100; i >= 0; --i) renderer.render(device.native_d3d_device(), 1920, 1080, &state, {}, false,
            {true, i / 100.0F});
        expect(renderer.rasterizations() == text_draws && renderer.progress_updates() > 1,
            "progress only paints a small stripe without font layout");
        state.current.title = L"新的当前歌曲";
        renderer.render(device.native_d3d_device(), 1920, 1080, &state, {}, false, queue_phase);
        expect(renderer.rasterizations() == text_draws + 1, "current metadata participates in card cache identity");
        for (const auto& size : {std::pair{3840U, 2160U}, {1280U, 720U}, {960U, 540U}, {1024U, 576U}, {640U, 360U}}) {
            const auto& scaled = renderer.render(device.native_d3d_device(), size.first, size.second, &state, {}, false, queue_phase);
            expect(scaled.visible && scaled.x + scaled.width <= size.first
                && scaled.y + scaled.height <= size.second, "five-row card fits scaled output");
        }
        state.queue.clear();
        expect(renderer.render(device.native_d3d_device(), 1920, 1080, &state, {}, false, queue_phase).visible,
            "empty queue has its own prompt");
        for (const bool has_current : {false, true}) {
            HostHudState empty;
            empty.options.queue_enabled = true;
            if (has_current) empty.current = {L"当前歌曲", L"当前歌手"};
            const auto card = renderer.render(device.native_d3d_device(), 1920, 1080, &empty, {}, false, queue_phase);
            const auto pixels = read_card(card, device.native_d3d_device());
            const int top = 84 + (has_current ? 70 : 0);
            int left = 500, right = -1, first = top + 60, last = -1;
            for (int y = top; y < top + 60; ++y) for (int x = 22; x < 478; ++x) {
                const auto i = (y * 500 + x) * 4;
                if (pixels[i] > 50 && pixels[i + 1] > pixels[i] + 8 && pixels[i + 2] > pixels[i + 1] + 8) {
                    left = std::min(left, x); right = std::max(right, x);
                    first = std::min(first, y); last = std::max(last, y);
                }
            }
            expect(right >= left && std::abs((left + right) / 2.0F - 250) <= 2
                && std::abs((first + last) / 2.0F - (top + 30)) <= 4,
                "empty-list prompt is centered in its row with or without a current song");
            if (argc > 1) save_card(std::filesystem::path(argv[1])
                / (has_current ? "empty-queue-current.png" : "empty-queue.png"), card, device.native_d3d_device());
        }

        {
            HostHudRenderer animated;
            HostHudState content;
            content.options = {true, true, false};
            content.current = {L"当前", L"歌手"};
            content.queue = {{L"一", L""}, {L"二", L""}, {L"三", L""}, {L"四", L""}};
            HostHudPresentation phase{false, 0, 1, 0, true};
            animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            phase.monotonic_seconds = .15;
            auto card = animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            expect(card.visible && card.opacity == 1 && !card.animating && animated.rasterizations() == 1,
                "QR starts opaque with one cached card");
            for (int i = 0; i < 100; ++i) {
                ++content.revision; ++phase.program_instance;
                content.queue.front().title = std::to_wstring(i);
                content.current.title = std::to_wstring(i);
                auto same_image = std::make_shared<HostHudQrImage>(*image);
                ++same_image->network_revision;
                card = animated.render(device.native_d3d_device(), 1920, 1080, &content, same_image, true, phase);
                expect(card.visible && card.opacity == 1 && !card.animating && animated.rasterizations() == 1,
                    "QR ignores queue, program and download-style revision updates");
            }
            content.network_name = L"新的网络名";
            card = animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            expect(card.opacity == 1 && !card.animating && animated.rasterizations() == 2,
                "network text can refresh without replaying QR animation");
            animated.reset();
            card = animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            expect(card.opacity == 1 && !card.animating && animated.rasterizations() == 1,
                "GPU cache reset preserves presentation state");
            card = animated.render(device.native_d3d_device(), 1920, 1080, &content, image, false, phase);
            expect(!card.visible, "actual disconnection still hides the card");
            card = animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            expect(card.visible && card.opacity == 1 && !card.animating && animated.rasterizations() == 1,
                "network recovery restores the cached QR without an initial fade");
            const auto qr_revision = card.revision;
            phase.queue_visible = true; phase.progress = .8F; phase.monotonic_seconds = 1;
            animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            phase.monotonic_seconds = 1.075;
            card = animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            expect(card.opacity > .49F && card.opacity < .51F && card.revision == qr_revision
                && animated.rasterizations() == 1, "fade-out changes opacity, never QR pixels or fonts");
            phase.monotonic_seconds = 1.15;
            animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            phase.monotonic_seconds = 1.225;
            card = animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            expect(card.opacity > .49F && card.opacity < .51F && card.height == 455
                && animated.rasterizations() == 2, "fade-in reuses one newly cached list");
            phase.monotonic_seconds = 1.3;
            animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            content.queue.front().title = L"顶歌后的下一首";
            content.queue.pop_back();
            phase.monotonic_seconds = 1.31;
            card = animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            expect(card.opacity == 1 && card.animating && card.height == 385
                && animated.rasterizations() == 3, "queue content blends internally without zeroing the card");
            const auto progress = read_card(card, device.native_d3d_device());
            expect(progress[(64 * 500 + 100) * 4] > 200 && progress[(64 * 500 + 432) * 4] < 100,
                "queue mutation preserves the current 80 percent progress, not a new countdown");
            HostHudRenderer reference;
            const auto target_pixels = read_card(reference.render(device.native_d3d_device(), 1920, 1080,
                &content, image, true, {true, .8F}), device.native_d3d_device());
            phase.monotonic_seconds = 1.385;
            card = animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            const auto halfway = read_card(card, device.native_d3d_device());
            expect(halfway != progress && halfway != target_pixels && card.opacity == 1 && card.animating,
                "old and new row pixels overlap halfway through the content fade");
            if (argc > 1) save_card(std::filesystem::path(argv[1]) / "queue-content-halfway.png",
                card, device.native_d3d_device());
            expect(std::equal(progress.begin(), progress.begin() + 80 * 500 * 4, halfway.begin()),
                "heading and progress never fade with the rows");
            for (int i = 0; i <= 15; ++i) {
                ++content.revision;
                phase.monotonic_seconds = 1.385 + i * .005;
                card = animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            }
            expect(!card.animating && card.opacity == 1 && animated.rasterizations() == 3
                && read_card(card, device.native_d3d_device()) == target_pixels,
                "revision-only refreshes do not restart the 150ms blend or re-layout text");
            phase.program_instance = 2; phase.progress = 0; phase.monotonic_seconds = 2;
            animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            const auto progress_updates = animated.progress_updates();
            phase.monotonic_seconds = 2.075;
            animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            phase.monotonic_seconds = 2.15;
            card = animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            expect(card.opacity == 1 && !card.animating && animated.rasterizations() == 3
                && animated.progress_updates() == progress_updates,
                "song identity alone neither animates nor rerasterizes the list");
            const auto stable_revision = card.revision;
            for (int i = 0; i < 100; ++i) {
                ++content.revision;
                phase.monotonic_seconds += .016;
                card = animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
                expect(card.opacity == 1 && !card.animating && card.revision == stable_revision,
                    "static list does not perform GPU updates on transport notifications");
            }
            content.queue.push_back({L"新增到队列", L"歌手"});
            phase.monotonic_seconds = 4;
            card = animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            expect(card.opacity == 1 && card.animating && card.height == 455,
                "growing list keeps its shell visible while rows blend");
            phase.monotonic_seconds = 4.075;
            card = animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            const auto expanded = read_card(card, device.native_d3d_device());
            const auto same_pixel = [&](int y1, int y2) {
                const auto first = (y1 * 500 + 450) * 4, second = (y2 * 500 + 450) * 4;
                return std::equal(expanded.begin() + first, expanded.begin() + first + 4, expanded.begin() + second);
            };
            expect(same_pixel(382, 384) && same_pixel(384, 386),
                "growing rows never inherit the shorter cached card's bottom border");
            content.queue.front().artist = L"更新歌手";
            card = animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            expect(card.opacity == 1 && card.animating, "another real list edit blends from the currently visible rows");
            phase.monotonic_seconds = 4.225;
            card = animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            expect(card.visible && !card.animating && card.opacity == 1,
                "interrupted content blend stops after its own bounded interval");
            const auto expected = read_card(reference.render(device.native_d3d_device(), 1920, 1080,
                &content, image, true, {true, 0}), device.native_d3d_device());
            expect(read_card(card, device.native_d3d_device()) == expected,
                "resizing and interrupted blending converge to the exact new list");
            if (argc > 1) save_card(std::filesystem::path(argv[1]) / "queue-content-finished.png",
                card, device.native_d3d_device());
            content.current.title = L"新歌曲接管";
            phase.monotonic_seconds = 5;
            animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            phase.queue_visible = false; phase.monotonic_seconds = 5.075;
            card = animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            const auto unblended = read_card(reference.render(device.native_d3d_device(), 1920, 1080,
                &content, image, true, {true, 0}), device.native_d3d_device());
            expect(read_card(card, device.native_d3d_device()) == unblended,
                "leaving the list finishes its rows before the real scene fade-out");
            phase.monotonic_seconds = 5.375;
            card = animated.render(device.native_d3d_device(), 1920, 1080, &content, image, true, phase);
            expect(card.visible && card.height == 244 && card.opacity == 1 && !card.animating,
                "real queue-to-QR transition still finishes at 300ms");
        }

        for (const auto& size : {std::pair{1920U, 1080U}, {3840U, 2160U}, {1280U, 720U},
                {960U, 540U}, {1024U, 576U}, {640U, 360U}}) for (const bool has_current : {false, true}) {
            HostHudRenderer resized_list, reference;
            HostHudState content;
            content.options.queue_enabled = true;
            if (has_current) content.current = {L"当前播放", L"当前歌手"};
            const auto set_rows = [&](std::size_t count) {
                content.queue.clear();
                for (std::size_t i = 0; i < count; ++i)
                    content.queue.push_back({L"歌曲 " + std::to_wstring(i + 1), L"歌手"});
                ++content.revision;
            };
            set_rows(4);
            HostHudPresentation phase{true, .5F, 1, 0, false};
            resized_list.render(device.native_d3d_device(), size.first, size.second, &content, {}, false, phase);
            phase.transitions_enabled = true;
            for (const auto count : {3U, 4U, 3U, 0U, 4U, 3U, 4U}) {
                set_rows(count); phase.monotonic_seconds += 1;
                auto card = resized_list.render(device.native_d3d_device(), size.first, size.second,
                    &content, {}, false, phase);
                const auto rows = (has_current ? 1U : 0U) + std::max(1U, count);
                const auto expected_height = static_cast<std::uint32_t>(std::ceil(
                    (105.0F + 70.0F * rows) * std::min(size.first / 1920.0F, size.second / 1080.0F)));
                expect(card.visible && card.opacity == 1 && card.height == expected_height,
                    "row count, not old bitmap dimensions, controls the target card");
                const auto draws = resized_list.rasterizations();
                const auto started = phase.monotonic_seconds;
                for (int tick = 1; tick <= 10; ++tick) {
                    ++content.revision; phase.monotonic_seconds = started + tick * .016;
                    card = resized_list.render(device.native_d3d_device(), size.first, size.second,
                        &content, {}, false, phase);
                    expect(card.visible && card.opacity == 1 && card.height == expected_height,
                        "changing row count never blanks or re-fades the card");
                }
                expect(!card.animating && resized_list.rasterizations() == draws,
                    "resized row transition ends without repeated font layout");
                const auto expected = read_card(reference.render(device.native_d3d_device(), size.first,
                    size.second, &content, {}, false, {true, .5F}), device.native_d3d_device());
                expect(read_card(card, device.native_d3d_device()) == expected,
                    "4-to-3, 3-to-4 and empty-list transitions discard all stale row pixels");
            }
        }

        expect(LanStateMonitor::usable_ipv4(0xc0a80102) && !LanStateMonitor::usable_ipv4(0x7f000001)
            && !LanStateMonitor::usable_ipv4(0xa9fe0001), "LAN is independent of Internet reachability");
        expect(LanStateMonitor::usable_adapter(L"Wi-Fi", 71, true)
            && !LanStateMonitor::usable_adapter(L"Radmin VPN", 6, true)
            && !LanStateMonitor::usable_adapter(L"Ethernet", 6, false), "adapter filtering");

        const auto handle = show_host_create(); expect(handle != nullptr, "Host");
        auto* host = static_cast<ShowHost*>(handle);
        ShowHostLanState lan{sizeof(lan), 1};
        expect(show_host_get_lan_state(handle, &lan) && lan.revision > 0, "initial LAN snapshot");
        lan.abi_version = 2; expect(!show_host_get_lan_state(handle, &lan), "version validation");
        wchar_t name[] = L"test network", title[] = L"next song", current[] = L"current song";
        ShowHostHudQueueItem item{title, L"artist"};
        ShowHostAudienceHudState input{sizeof(input), 1, 3, 1, 1, name, &item, current, L"current artist"};
        expect(show_host_set_audience_hud_state(handle, &input), "HUD input");
        const auto published = host->hud.state.load();
        ++input.revision;
        expect(show_host_set_audience_hud_state(handle, &input) && host->hud.state.load() == published,
            "same visible content keeps the snapshot despite a newer transport revision");
        name[0] = title[0] = current[0] = L'X';
        expect(host->hud.state.load()->network_name == L"test network"
            && host->hud.state.load()->queue[0].title == L"next song"
            && host->hud.state.load()->current.title == L"current song", "borrowed strings copied");
        input.struct_size = offsetof(ShowHostAudienceHudState, current_title);
        expect(show_host_set_audience_hud_state(handle, &input)
            && host->hud.state.load()->current.title.empty(), "original HUD prefix remains accepted");
        ++input.struct_size;
        expect(!show_host_set_audience_hud_state(handle, &input), "partial trailing fields rejected");
        input.struct_size = sizeof(input);
        input.queue_count = 5; expect(!show_host_set_audience_hud_state(handle, &input), "queue cap");
        ShowHostPhoneOrderQrImage qr{sizeof(qr), 1, image->revision, image->pixel_size,
            image->modules, image->png.data(), static_cast<std::uint32_t>(image->png.size()), 0};
        expect(show_host_set_phone_order_qr_image(handle, &qr), "PNG accepted");
        image->png[8] ^= 1;
        expect(host->hud.qr.load()->png[8] != image->png[8], "PNG copied before return");
        qr.reserved = 1; expect(!show_host_set_phone_order_qr_image(handle, &qr), "reserved rejected");
        qr.reserved = 0;
        std::atomic<int> notifications{};
        show_host_set_lan_state_callback(handle, +[](void* context, std::uint64_t, bool) {
            static_cast<std::atomic<int>*>(context)->fetch_add(1);
        }, &notifications);
        const auto network_revision = host->hud.lan_revision.load();
        SendMessageW(host->window, kHostLanChangedMessage, 0, 0);
        expect(notifications.load() == 0 && host->hud.lan_revision.load() == network_revision
            && host->hud.qr.load()->network_revision == network_revision,
            "unchanged OS notifications do not invalidate QR or notify App again");
        auto obsolete = std::make_shared<HostHudQrImage>(*host->hud.qr.load());
        obsolete->network_revision = network_revision - 1;
        host->hud.qr.store(std::move(obsolete));
        expect(host->hud.qr.load()->network_revision != host->hud.lan_revision.load(),
            "old QR stays gated until App confirms current network image");
        expect(show_host_set_phone_order_qr_image(handle, &qr)
            && host->hud.qr.load()->network_revision == host->hud.lan_revision.load(),
            "unchanged image can confirm a new network epoch");
        show_host_set_lan_state_callback(handle, nullptr, nullptr);
        const auto count = notifications.load();
        SendMessageW(host->window, kHostLanChangedMessage, 0, 0);
        expect(notifications.load() == count, "callback unregister completes before return");
        expect(show_host_set_phone_order_qr_image(handle, nullptr) && !host->hud.qr.load(), "clear image");
        expect(!show_host_notify_playback_action(handle, 99, 1)
            && !show_host_notify_playback_action(handle, SHOW_HOST_HUD_ACTION_PLAY, 0),
            "action API rejects invalid action and zero sequence");
        expect(show_host_notify_playback_action(handle, SHOW_HOST_HUD_ACTION_PAUSE, 1),
            "action API accepts pause without changing playback");
        const auto pause_event = host->hud.action.load();
        expect(pause_event && pause_event->action == HostHudAction::pause
            && show_host_notify_playback_action(handle, SHOW_HOST_HUD_ACTION_PLAY, 1)
            && host->hud.action.load() == pause_event, "duplicate sequence cannot replace or refresh pause");
        expect(show_host_notify_playback_action(handle, SHOW_HOST_HUD_ACTION_SKIP, 3)
            && show_host_notify_playback_action(handle, SHOW_HOST_HUD_ACTION_REPLAY, 2)
            && host->hud.action.load()->action == HostHudAction::skip,
            "a late action never replaces the latest one");
        expect(show_host_notify_playback_action(handle, SHOW_HOST_HUD_ACTION_PAUSE, 4)
            && show_host_notify_playback_action(handle, SHOW_HOST_HUD_ACTION_ACCOMPANIMENT, 5)
            && show_host_notify_playback_action(handle, SHOW_HOST_HUD_ACTION_VOLUME_UP, 6),
            "rapid audio changes are accepted while paused");
        const auto adjusted = host->hud.action.load();
        expect(adjusted->action == HostHudAction::volume_up && adjusted->pause_active
            && evaluate_host_hud_action(adjusted.get(), adjusted->started + 3).action
                == HostHudAction::pause, "only the last adjustment stays before restoring pause");
        expect(show_host_notify_playback_action(handle, SHOW_HOST_HUD_ACTION_PLAY, 7)
            && show_host_notify_playback_action(handle, SHOW_HOST_HUD_ACTION_VOLUME_DOWN, 8)
            && !host->hud.action.load()->pause_active, "play cancels paused fallback immediately");
        expect(show_host_notify_playback_action(handle, SHOW_HOST_HUD_ACTION_PAUSE, 9)
            && show_host_notify_playback_action(handle, SHOW_HOST_HUD_ACTION_VOCAL, 10)
            && show_host_notify_playback_action(handle, SHOW_HOST_HUD_ACTION_NONE, 11)
            && host->hud.action.load()->action == HostHudAction::none
            && !host->hud.action.load()->pause_active,
            "disabling indicators clears the visible action and its paused fallback");
        expect(show_host_notify_playback_action(handle, SHOW_HOST_HUD_ACTION_PAUSE, 12)
            && show_host_notify_playback_action(handle, SHOW_HOST_HUD_ACTION_PITCH_UP, 13)
            && show_host_notify_playback_action(handle, SHOW_HOST_HUD_ACTION_PITCH_UP, 14)
            && host->hud.action.load()->sequence == 14,
            "repeated pitch requests are shown without requiring any audio value change");
        expect(show_host_notify_playback_action(handle, SHOW_HOST_HUD_ACTION_PITCH_DOWN, 15)
            && show_host_notify_playback_action(handle, SHOW_HOST_HUD_ACTION_PITCH_UP, 14),
            "pitch action API accepts both directions and ignores stale messages");
        const auto pitch = host->hud.action.load();
        expect(pitch->action == HostHudAction::pitch_down && pitch->pause_active
            && evaluate_host_hud_action(pitch.get(), pitch->started + 3).action == HostHudAction::pause,
            "latest pitch request cuts back to pause after three seconds");
        expect(!show_host_notify_playback_action(handle, SHOW_HOST_HUD_ACTION_PITCH_DOWN + 1, 16),
            "the extended action range still rejects unknown actions");
        expect(!show_host_set_buffering_hud(nullptr, true, 0)
                && show_host_notify_playback_action(handle, SHOW_HOST_HUD_ACTION_NONE, 16)
                && show_host_set_buffering_hud(handle, true, 0), "buffering needs a host but no playing media");
        const auto wait_event = host->hud.action.load();
        expect(wait_event->buffering && wait_event->sequence == 16
                && show_host_set_buffering_hud(handle, true, 0)
                && host->hud.action.load() == wait_event, "same rate does not submit another HUD refresh");
        expect(show_host_set_buffering_hud(handle, true, 4096)
                && host->hud.action.load()->bytes_per_second == 4096
                && show_host_set_buffering_hud(handle, false, 0)
                && !host->hud.action.load()->buffering, "rate update and recovery");
        static_assert(static_cast<std::uint32_t>(HostHudAction::pitch_up) == SHOW_HOST_HUD_ACTION_PITCH_UP);
        static_assert(static_cast<std::uint32_t>(HostHudAction::pitch_down) == SHOW_HOST_HUD_ACTION_PITCH_DOWN);
        expect(!host->hud.physical_output.initialized(), "controller-only mode creates no HUD visual");
        expect(!host->hud.animation_timer_active, "controller-only mode never starts an animation timer");
        show_host_set_lan_state_callback(handle, nullptr, nullptr);
        show_host_destroy(handle);
    }
    {
        const auto handle=show_host_create();
        expect(handle!=nullptr,"announcement Host");
        auto* host=static_cast<ShowHost*>(handle);
        ShowHostStageOverlayState announcement{};
        announcement.struct_size=sizeof(announcement);
        announcement.revision=1;
        announcement.flags=SHOW_STAGE_OVERLAY_ANNOUNCEMENT_VISIBLE;
        announcement.qr_decoration.struct_size=sizeof(ShowHostStageOverlayAsset);
        announcement.announcement_decoration.struct_size=sizeof(ShowHostStageOverlayAsset);
        wchar_t message[]=L"固定公告 · 正在播放只是普通文字";
        announcement.announcement_text=message;
        expect(show_host_set_stage_overlay_state(handle,&announcement),"existing plain text ABI accepts announcement");
        const auto first=host->hud.announcement.load();
        expect(first&&first->visible&&first->submission,"text independent of a media program");
        expect(show_host_set_stage_overlay_state(handle,&announcement)
            &&host->hud.announcement.load()->submission>first->submission,
            "identical text at the same public revision restarts presentation");
        message[0]=L'X';
        expect(host->hud.announcement.load()->text==first->text,"announcement owns its string");
        std::wstring too_long(kHostAnnouncementMaxTextUnits+1,L'a');
        announcement.announcement_text=too_long.c_str();
        const auto accepted=host->hud.announcement.load();
        expect(!show_host_set_stage_overlay_state(handle,&announcement)
            &&host->hud.announcement.load()==accepted,"oversized text leaves prior content intact");
        expect(show_host_get_active_video_decoder_owners(handle)==0,"announcement never starts a decoder");
        show_host_destroy(handle);
    }
    CoUninitialize();
    std::cout << "Audience HUD cache, network gate, scaling and additive FFI passed.\n";
}
