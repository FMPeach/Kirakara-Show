#import <Cocoa/Cocoa.h>
#import <CoreGraphics/CoreGraphics.h>
#import <ImageIO/ImageIO.h>
#import <Metal/Metal.h>
#import <MetalKit/MetalKit.h>
#import <QuartzCore/QuartzCore.h>
#import <UniformTypeIdentifiers/UniformTypeIdentifiers.h>

#include "kirakara/show/config.hpp"
#include "kirakara/show/lrc_parser.hpp"
#include "kirakara/show/project_parser.hpp"
#include "kirakara/show/skia/lyric_renderer.hpp"
#include "kirakara/show/skia/song_title_renderer.hpp"
#include "kirakara/show/song_title.hpp"
#include "kirakara/show/timeline.hpp"

#include <include/core/SkCanvas.h>
#include <include/core/SkColorSpace.h>
#include <include/core/SkColorType.h>
#include <include/core/SkImageInfo.h>
#include <include/core/SkSurface.h>
#include <include/gpu/ganesh/GrDirectContext.h>
#include <include/gpu/ganesh/GrTypes.h>
#include <include/gpu/ganesh/SkSurfaceGanesh.h>
#include <include/gpu/ganesh/mtl/GrMtlBackendContext.h>
#include <include/gpu/ganesh/mtl/GrMtlDirectContext.h>
#include <include/gpu/ganesh/mtl/SkSurfaceMetal.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using namespace kirakara::show;

std::wstring utf8_to_wide(std::string_view value) {
    std::wstring out;
    out.reserve(value.size());
    for (std::size_t i = 0; i < value.size();) {
        const auto b0 = static_cast<unsigned char>(value[i]);
        std::uint32_t cp = 0xFFFDU;
        std::size_t step = 1;
        if ((b0 & 0x80U) == 0) {
            cp = b0;
            step = 1;
        } else if ((b0 & 0xE0U) == 0xC0U && i + 1 < value.size()) {
            const auto b1 = static_cast<unsigned char>(value[i + 1]);
            if ((b1 & 0xC0U) == 0x80U) {
                cp = ((b0 & 0x1FU) << 6U) | (b1 & 0x3FU);
                step = 2;
            }
        } else if ((b0 & 0xF0U) == 0xE0U && i + 2 < value.size()) {
            const auto b1 = static_cast<unsigned char>(value[i + 1]);
            const auto b2 = static_cast<unsigned char>(value[i + 2]);
            if ((b1 & 0xC0U) == 0x80U && (b2 & 0xC0U) == 0x80U) {
                cp = ((b0 & 0x0FU) << 12U) | ((b1 & 0x3FU) << 6U) | (b2 & 0x3FU);
                step = 3;
            }
        } else if ((b0 & 0xF8U) == 0xF0U && i + 3 < value.size()) {
            const auto b1 = static_cast<unsigned char>(value[i + 1]);
            const auto b2 = static_cast<unsigned char>(value[i + 2]);
            const auto b3 = static_cast<unsigned char>(value[i + 3]);
            if ((b1 & 0xC0U) == 0x80U && (b2 & 0xC0U) == 0x80U && (b3 & 0xC0U) == 0x80U) {
                cp = ((b0 & 0x07U) << 18U) | ((b1 & 0x3FU) << 12U)
                    | ((b2 & 0x3FU) << 6U) | (b3 & 0x3FU);
                step = 4;
            }
        }
        out.push_back(static_cast<wchar_t>(cp));
        i += step;
    }
    return out;
}

std::string read_file_bytes(const std::string& path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) return {};
    return {std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{}};
}

bool save_rgba8_png(const std::string& path, const std::uint8_t* rgba,
        std::uint32_t width, std::uint32_t height) {
    if (!rgba || width == 0 || height == 0) return false;
    const std::size_t row_bytes = static_cast<std::size_t>(width) * 4U;
    const std::size_t byte_count = row_bytes * static_cast<std::size_t>(height);

    CFDataRef data = CFDataCreate(kCFAllocatorDefault, rgba, static_cast<CFIndex>(byte_count));
    if (!data) return false;
    CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
    CFRelease(data);
    if (!provider) return false;

    CGColorSpaceRef color_space = CGColorSpaceCreateDeviceRGB();
    CGImageRef image = CGImageCreate(
        width,
        height,
        8,
        32,
        row_bytes,
        color_space,
        static_cast<CGBitmapInfo>(kCGImageAlphaPremultipliedLast) | kCGBitmapByteOrder32Big,
        provider,
        nullptr,
        false,
        kCGRenderingIntentDefault);
    CGColorSpaceRelease(color_space);
    CGDataProviderRelease(provider);
    if (!image) return false;

    const std::filesystem::path fs_path(path);
    if (fs_path.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(fs_path.parent_path(), ec);
    }

    NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
    CGImageDestinationRef dest = CGImageDestinationCreateWithURL(
        (__bridge CFURLRef)url,
        (__bridge CFStringRef)UTTypePNG.identifier,
        1,
        nullptr);
    if (!dest) {
        CGImageRelease(image);
        return false;
    }
    CGImageDestinationAddImage(dest, image, nullptr);
    const bool ok = CGImageDestinationFinalize(dest);
    CFRelease(dest);
    CGImageRelease(image);
    return ok;
}

std::string default_sample_lrc() {
    return "@ruby=今日,きょ[00:04:00]う\n"
           "【@A+B】[00:01:00]{今日|きょ[00:04:00]う>today}[00:06:00]は[00:07:00]　[00:07:30]き[00:08:00]ら[00:08:50]き[00:09:00]ら[00:10:00]\n"
           "【@B】[00:03:00]リ[00:04:00]ア[00:05:00]ル[00:06:00]タ[00:07:00]イ[00:08:00]ム[00:09:00]字[00:10:00]幕[00:11:00]\n"
           "[00:12:00]音[00:13:00]楽[00:14:00]を[00:15:00]読[00:16:00]み[00:17:00]込[00:18:00]め[00:19:00]ま[00:20:00]す[00:21:00]\n";
}

struct DemoOptions {
    std::string lyric_path;
    std::string config_path;
    std::string export_frame_path;
    std::string font_override;
    bool exit_after_export{};
    bool use_metal{true};
    bool has_time{};
    double initial_time{};
    std::uint32_t width{1280};
    std::uint32_t height{720};
    std::optional<bool> font_bold;
    std::optional<bool> ruby_bold;
    std::optional<bool> ruby2_bold;
    std::vector<std::pair<std::string, std::string>> role_names;
    std::vector<std::pair<std::string, std::string>> role_images;
    std::vector<std::pair<std::string, float>> role_scales;
    std::vector<std::pair<std::string, float>> role_offsets_y;
    std::vector<std::tuple<std::string, float, float>> role_margins;
};

struct DemoState {
    PreparedDocument document;
    AppConfig app_config{default_app_config()};
    skia::LyricRenderer lyric_renderer;
    skia::SongTitleRenderer title_renderer;
    double current_time{};
    double duration{25.0};
    bool playing{true};
    bool use_metal{true};
    std::chrono::steady_clock::time_point last_tick{std::chrono::steady_clock::now()};
    std::uint64_t frame_count{};
    double fps{};
    std::chrono::steady_clock::time_point fps_anchor{std::chrono::steady_clock::now()};

    bool initialize(const DemoOptions& opts) {
        use_metal = opts.use_metal;
        app_config = default_app_config();
        const std::string cfg_path = opts.config_path.empty()
            ? (std::filesystem::current_path() / "config" / "kirakara-show-default.json").string()
            : opts.config_path;
        if (std::filesystem::exists(cfg_path)) {
            static_cast<void>(load_app_config(utf8_to_wide(cfg_path), app_config));
        }

        std::string lyric_text;
        if (!opts.lyric_path.empty()) {
            lyric_text = read_file_bytes(opts.lyric_path);
            if (lyric_text.empty()) {
                std::cerr << "Failed to read lyric file: " << opts.lyric_path << "\n";
                return false;
            }
        } else {
            lyric_text = default_sample_lrc();
        }

        const auto parsed = parse_project_text(lyric_text, app_config);
        document = parsed.document;
        app_config = parsed.config;

        if (!opts.font_override.empty()) {
            const auto wide_font = utf8_to_wide(opts.font_override);
            app_config.font_family = wide_font;
            app_config.font_families = {wide_font};
        }
        if (opts.font_bold.has_value()) app_config.style.font_bold = *opts.font_bold;
        if (opts.ruby_bold.has_value()) app_config.style.ruby_bold = *opts.ruby_bold;
        if (opts.ruby2_bold.has_value()) app_config.style.ruby2_bold = *opts.ruby2_bold;

        for (const auto& [role, name] : opts.role_names) {
            auto& profile = app_config.style.character_profiles[role];
            profile.display_name = name;
            profile.show_label = true;
            app_config.style.show_role_labels = true;
        }
        for (const auto& [role, img] : opts.role_images) {
            auto& profile = app_config.style.character_profiles[role];
            profile.image_path = utf8_to_wide(img);
            profile.image_mode = true;
            profile.show_label = true;
            app_config.style.show_role_labels = true;
        }
        for (const auto& [role, scale] : opts.role_scales) {
            app_config.style.character_profiles[role].label_scale =
                std::clamp(scale, 10.0F, 400.0F);
        }
        for (const auto& [role, off_y] : opts.role_offsets_y) {
            app_config.style.character_profiles[role].label_offset_y = off_y;
        }
        for (const auto& [role, ml, mr] : opts.role_margins) {
            auto& profile = app_config.style.character_profiles[role];
            profile.label_margin_left = ml;
            profile.label_margin_right = mr;
        }

        duration = 5.0;
        for (const auto& line : document.lines) {
            duration = std::max(duration, line.end_time + 2.0);
        }
        if (app_config.song_title.enabled) {
            duration = std::max(duration, app_config.song_title.duration + 1.0);
        }
        current_time = opts.has_time ? std::clamp(opts.initial_time, 0.0, duration) : 0.0;
        playing = !opts.has_time;

        if (!lyric_renderer.initialize() || !title_renderer.initialize()) {
            std::cerr << "Failed to initialize Skia renderers\n";
            return false;
        }
        if (!app_config.font_families.empty()) {
            lyric_renderer.set_font_families(app_config.font_families);
        } else if (!app_config.font_family.empty()) {
            lyric_renderer.set_font_family(app_config.font_family);
        }
        return true;
    }

    bool render_to_canvas(SkCanvas* canvas, std::uint32_t width, std::uint32_t height,
            float dpi_scale) {
        if (!canvas || width == 0 || height == 0) return false;
        if (!lyric_renderer.attach_canvas(canvas, width, height, dpi_scale)) return false;
        if (!lyric_renderer.render(document, current_time, app_config.engine, app_config.style)) {
            return false;
        }
        if (app_config.song_title.enabled && !app_config.song_title.blocks.empty()) {
            if (!title_renderer.attach_canvas(canvas, width, height, dpi_scale)) return false;
            if (!title_renderer.render(
                    app_config.song_title, current_time, app_config.engine.fade_duration)) {
                return false;
            }
        }
        return true;
    }

    bool export_frame_cpu(const std::string& path, std::uint32_t width, std::uint32_t height) {
        std::vector<std::uint8_t> pixels(
            static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U, 0);
        if (!lyric_renderer.attach_rgba8_buffer(pixels.data(), width, height)) return false;
        if (!lyric_renderer.render(document, current_time, app_config.engine, app_config.style)) {
            return false;
        }
        if (app_config.song_title.enabled && !app_config.song_title.blocks.empty()) {
            if (!title_renderer.attach_pixel_buffer(pixels.data(), width, height, 0, false)) {
                return false;
            }
            if (!title_renderer.render(
                    app_config.song_title, current_time, app_config.engine.fade_duration)) {
                return false;
            }
        }
        return save_rgba8_png(path, pixels.data(), width, height);
    }

    bool export_frame_metal(const std::string& path, std::uint32_t width, std::uint32_t height,
            GrDirectContext* gr_context) {
        if (!gr_context) return false;
        const auto info = SkImageInfo::Make(
            static_cast<int>(width),
            static_cast<int>(height),
            kRGBA_8888_SkColorType,
            kPremul_SkAlphaType);
        auto surface = SkSurfaces::RenderTarget(
            gr_context,
            skgpu::Budgeted::kNo,
            info,
            4,
            kTopLeft_GrSurfaceOrigin,
            nullptr);
        if (!surface) {
            surface = SkSurfaces::RenderTarget(
                gr_context,
                skgpu::Budgeted::kNo,
                info,
                0,
                kTopLeft_GrSurfaceOrigin,
                nullptr);
        }
        if (!surface) return false;
        if (!render_to_canvas(surface->getCanvas(), width, height, 1.0F)) return false;
        gr_context->flushAndSubmit(surface.get(), GrSyncCpu::kYes);

        std::vector<std::uint8_t> pixels(
            static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * 4U, 0);
        if (!surface->readPixels(info, pixels.data(), static_cast<std::size_t>(width) * 4U, 0, 0)) {
            return false;
        }
        return save_rgba8_png(path, pixels.data(), width, height);
    }

    void advance_clock() {
        const auto now = std::chrono::steady_clock::now();
        const double dt = std::chrono::duration<double>(now - last_tick).count();
        last_tick = now;
        if (playing) {
            current_time += std::max(0.0, dt);
            if (current_time > duration) current_time = 0.0;
        }
        ++frame_count;
        const double elapsed = std::chrono::duration<double>(now - fps_anchor).count();
        if (elapsed >= 0.5) {
            fps = static_cast<double>(frame_count) / elapsed;
            frame_count = 0;
            fps_anchor = now;
        }
    }
};

bool parse_bool_flag(std::string_view value) {
    return value != "0" && value != "false" && value != "FALSE";
}

bool parse_args(int argc, const char** argv, DemoOptions& opts) {
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            std::cout
                << "Usage: kirakara_show_macos_demo [lyric.lrc|project.krl] [options]\n"
                << "  --time=<sec>\n"
                << "  --backend=metal|cpu\n"
                << "  --font=<family>\n"
                << "  --config=<json>\n"
                << "  --font-bold=0|1 --ruby-bold=0|1 --ruby2-bold=0|1\n"
                << "  --width=<px> --height=<px>\n"
                << "  --export-frame=<out.png> [--exit-after-export]\n";
            return false;
        }
        if (arg.starts_with("--time=")) {
            opts.initial_time = std::strtod(std::string{arg.substr(7)}.c_str(), nullptr);
            opts.has_time = true;
        } else if (arg.starts_with("--backend=")) {
            const auto val = arg.substr(10);
            opts.use_metal = (val != "cpu");
        } else if (arg.starts_with("--font=")) {
            opts.font_override = std::string{arg.substr(7)};
        } else if (arg.starts_with("--config=")) {
            opts.config_path = std::string{arg.substr(9)};
        } else if (arg.starts_with("--export-frame=")) {
            opts.export_frame_path = std::string{arg.substr(15)};
        } else if (arg == "--exit-after-export") {
            opts.exit_after_export = true;
        } else if (arg.starts_with("--width=")) {
            opts.width = static_cast<std::uint32_t>(
                std::max(1, std::atoi(std::string{arg.substr(8)}.c_str())));
        } else if (arg.starts_with("--height=")) {
            opts.height = static_cast<std::uint32_t>(
                std::max(1, std::atoi(std::string{arg.substr(9)}.c_str())));
        } else if (arg.starts_with("--font-bold=")) {
            opts.font_bold = parse_bool_flag(arg.substr(12));
        } else if (arg.starts_with("--ruby-bold=")) {
            opts.ruby_bold = parse_bool_flag(arg.substr(12));
        } else if (arg.starts_with("--ruby2-bold=")) {
            opts.ruby2_bold = parse_bool_flag(arg.substr(13));
        } else if (arg.starts_with("--role-label-name=")) {
            const auto val = arg.substr(18);
            const auto eq = val.find('=');
            if (eq != std::string_view::npos && eq > 0) {
                opts.role_names.emplace_back(
                    std::string{val.substr(0, eq)}, std::string{val.substr(eq + 1)});
            }
        } else if (arg.starts_with("--role-image=")) {
            const auto val = arg.substr(13);
            const auto eq = val.find('=');
            if (eq != std::string_view::npos && eq > 0) {
                opts.role_images.emplace_back(
                    std::string{val.substr(0, eq)}, std::string{val.substr(eq + 1)});
            }
        } else if (arg.starts_with("--role-label-scale=")) {
            const auto val = arg.substr(19);
            const auto eq = val.find('=');
            if (eq != std::string_view::npos && eq > 0) {
                opts.role_scales.emplace_back(
                    std::string{val.substr(0, eq)},
                    std::strtof(std::string{val.substr(eq + 1)}.c_str(), nullptr));
            }
        } else if (arg.starts_with("--role-label-offset-y=")) {
            const auto val = arg.substr(22);
            const auto eq = val.find('=');
            if (eq != std::string_view::npos && eq > 0) {
                opts.role_offsets_y.emplace_back(
                    std::string{val.substr(0, eq)},
                    std::strtof(std::string{val.substr(eq + 1)}.c_str(), nullptr));
            }
        } else if (arg.starts_with("--role-label-margins=")) {
            const auto val = arg.substr(21);
            const auto eq = val.find('=');
            const auto comma = eq == std::string_view::npos ? std::string_view::npos
                : val.find(',', eq + 1);
            if (eq != std::string_view::npos && comma != std::string_view::npos && eq > 0) {
                opts.role_margins.emplace_back(
                    std::string{val.substr(0, eq)},
                    std::strtof(std::string{val.substr(eq + 1, comma - eq - 1)}.c_str(), nullptr),
                    std::strtof(std::string{val.substr(comma + 1)}.c_str(), nullptr));
            }
        } else if (!arg.starts_with("--")) {
            opts.lyric_path = std::string{arg};
        }
    }
    return true;
}

sk_sp<GrDirectContext> create_metal_context(id<MTLDevice> device, id<MTLCommandQueue> queue) {
    if (!device || !queue) return nullptr;
    GrMtlBackendContext backend{};
    backend.fDevice.retain((__bridge GrMTLHandle)device);
    backend.fQueue.retain((__bridge GrMTLHandle)queue);
    return GrDirectContexts::MakeMetal(backend);
}

}

@interface KirakaraMetalView : MTKView
@property (nonatomic, assign) DemoState* state;
@property (nonatomic, assign) GrDirectContext* grContext;
@property (nonatomic, strong) id<MTLCommandQueue> commandQueue;
@property (nonatomic, copy) void (^onStateChanged)(void);
@end

@implementation KirakaraMetalView

- (BOOL)acceptsFirstResponder {
    return YES;
}

- (void)keyDown:(NSEvent*)event {
    if (!self.state) {
        [super keyDown:event];
        return;
    }
    const bool shift = (event.modifierFlags & NSEventModifierFlagShift) != 0;
    const double step = shift ? 5.0 : 1.0;
    const unsigned short code = event.keyCode;
    if (code == 49) {
        self.state->playing = !self.state->playing;
        self.state->last_tick = std::chrono::steady_clock::now();
    } else if (code == 123) {
        self.state->current_time = std::max(0.0, self.state->current_time - step);
    } else if (code == 124) {
        self.state->current_time = std::min(self.state->duration, self.state->current_time + step);
    } else if (code == 15) {
        self.state->current_time = 0.0;
    } else if (code == 1) {
        const std::string out_path = "kirakara-macos-frame.png";
        const bool ok = self.grContext
            ? self.state->export_frame_metal(out_path, 1280, 720, self.grContext)
            : self.state->export_frame_cpu(out_path, 1280, 720);
        std::cout << (ok ? "Saved frame: " : "Failed to save frame: ") << out_path << "\n";
    } else if (code == 53) {
        [NSApp terminate:nil];
        return;
    } else {
        [super keyDown:event];
        return;
    }
    if (self.onStateChanged) self.onStateChanged();
}

@end

@interface KirakaraMetalAppDelegate : NSObject <NSApplicationDelegate, MTKViewDelegate, NSWindowDelegate>
@property (nonatomic, assign) DemoState* state;
@property (nonatomic, assign) GrDirectContext* grContext;
@property (nonatomic, strong) id<MTLDevice> device;
@property (nonatomic, strong) id<MTLCommandQueue> commandQueue;
@property (nonatomic, strong) NSWindow* window;
@property (nonatomic, strong) KirakaraMetalView* metalView;
@property (nonatomic, strong) NSSlider* slider;
@property (nonatomic, strong) NSButton* playButton;
@property (nonatomic, strong) NSTextField* statusLabel;
@end

@implementation KirakaraMetalAppDelegate

- (void)syncControls {
    if (!self.state) return;
    self.slider.doubleValue = self.state->current_time;
    self.playButton.title = self.state->playing ? @"Pause" : @"Play";
    self.statusLabel.stringValue = [NSString stringWithFormat:@"%05.2fs / %05.2fs  |  Skia + Metal  |  %.0f FPS",
        self.state->current_time, self.state->duration, self.state->fps];
}

- (void)onPlayToggle:(id)sender {
    (void)sender;
    if (!self.state) return;
    self.state->playing = !self.state->playing;
    self.state->last_tick = std::chrono::steady_clock::now();
    [self syncControls];
}

- (void)onSliderChanged:(NSSlider*)sender {
    if (!self.state) return;
    self.state->current_time = std::clamp(sender.doubleValue, 0.0, self.state->duration);
    [self syncControls];
}

- (void)applicationDidFinishLaunching:(NSNotification*)notification {
    (void)notification;
    const NSRect window_rect = NSMakeRect(120, 120, 1280, 768);
    self.window = [[NSWindow alloc]
        initWithContentRect:window_rect
                  styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable
                             | NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable)
                    backing:NSBackingStoreBuffered
                      defer:NO];
    self.window.title = @"Kirakara Show - macOS Skia + Metal";
    self.window.delegate = self;

    NSView* root = self.window.contentView;
    const CGFloat bar_h = 48.0;

    self.metalView = [[KirakaraMetalView alloc]
        initWithFrame:NSMakeRect(0, bar_h, window_rect.size.width, window_rect.size.height - bar_h)
               device:self.device];
    self.metalView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    self.metalView.colorPixelFormat = MTLPixelFormatBGRA8Unorm;
    self.metalView.framebufferOnly = NO;
    self.metalView.sampleCount = 1;
    self.metalView.preferredFramesPerSecond = 60;
    self.metalView.paused = NO;
    self.metalView.enableSetNeedsDisplay = NO;
    self.metalView.delegate = self;
    self.metalView.state = self.state;
    self.metalView.grContext = self.grContext;
    self.metalView.commandQueue = self.commandQueue;
    __weak KirakaraMetalAppDelegate* weak_self = self;
    self.metalView.onStateChanged = ^{
        [weak_self syncControls];
    };
    [root addSubview:self.metalView];

    self.playButton = [[NSButton alloc] initWithFrame:NSMakeRect(12, 10, 76, 28)];
    self.playButton.bezelStyle = NSBezelStyleRounded;
    self.playButton.target = self;
    self.playButton.action = @selector(onPlayToggle:);
    [root addSubview:self.playButton];

    self.slider = [[NSSlider alloc]
        initWithFrame:NSMakeRect(98, 12, window_rect.size.width - 390, 24)];
    self.slider.autoresizingMask = NSViewWidthSizable;
    self.slider.minValue = 0.0;
    self.slider.maxValue = self.state ? self.state->duration : 25.0;
    self.slider.continuous = YES;
    self.slider.target = self;
    self.slider.action = @selector(onSliderChanged:);
    [root addSubview:self.slider];

    self.statusLabel = [NSTextField labelWithString:@""];
    self.statusLabel.frame = NSMakeRect(window_rect.size.width - 282, 14, 270, 20);
    self.statusLabel.autoresizingMask = NSViewMinXMargin;
    self.statusLabel.alignment = NSTextAlignmentRight;
    self.statusLabel.font = [NSFont monospacedDigitSystemFontOfSize:12.0 weight:NSFontWeightRegular];
    [root addSubview:self.statusLabel];

    [self syncControls];
    [self.window makeKeyAndOrderFront:nil];
    [self.window makeFirstResponder:self.metalView];
    [NSApp activateIgnoringOtherApps:YES];
}

- (void)mtkView:(MTKView*)view drawableSizeWillChange:(CGSize)size {
    (void)view;
    (void)size;
}

- (void)drawInMTKView:(MTKView*)view {
    if (!self.state || !self.grContext) return;
    self.state->advance_clock();

    @autoreleasepool {
        id<CAMetalDrawable> drawable = view.currentDrawable;
        if (!drawable) return;

        auto surface = SkSurfaces::WrapMTKView(
            self.grContext,
            (__bridge GrMTLHandle)view,
            kTopLeft_GrSurfaceOrigin,
            static_cast<int>(view.sampleCount),
            kBGRA_8888_SkColorType,
            nullptr,
            nullptr);
        if (!surface) return;

        const auto w = static_cast<std::uint32_t>(surface->width());
        const auto h = static_cast<std::uint32_t>(surface->height());
        const float scale = view.window ? static_cast<float>(view.window.backingScaleFactor) : 1.0F;
        self.state->render_to_canvas(surface->getCanvas(), w, h, scale);
        self.grContext->flushAndSubmit(surface.get(), GrSyncCpu::kNo);

        id<MTLCommandBuffer> cmd = [self.commandQueue commandBuffer];
        [cmd presentDrawable:drawable];
        [cmd commit];
    }

    [self syncControls];
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)sender {
    (void)sender;
    return YES;
}

@end

int main(int argc, const char** argv) {
    @autoreleasepool {
        DemoOptions opts;
        if (!parse_args(argc, argv, opts)) {
            return 0;
        }

        DemoState state;
        if (!state.initialize(opts)) {
            return 1;
        }

        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        id<MTLCommandQueue> queue = device ? [device newCommandQueue] : nil;
        sk_sp<GrDirectContext> gr_context =
            (opts.use_metal || !opts.exit_after_export)
            ? create_metal_context(device, queue) : nullptr;

        if (!opts.export_frame_path.empty()) {
            bool exported = false;
            if (opts.use_metal) {
                if (!gr_context) {
                    std::cerr << "Metal context unavailable for export\n";
                    return 2;
                }
                exported = state.export_frame_metal(
                    opts.export_frame_path, opts.width, opts.height, gr_context.get());
            } else {
                exported = state.export_frame_cpu(
                    opts.export_frame_path, opts.width, opts.height);
            }
            if (!exported) {
                std::cerr << "Failed to export frame: " << opts.export_frame_path << "\n";
                return 3;
            }
            const auto info = state.lyric_renderer.backend_info();
            std::cout << "Exported " << opts.width << "x" << opts.height
                      << " (" << (opts.use_metal ? "metal" : "cpu")
                      << ", hw=" << (info.hardware_accelerated ? "1" : "0")
                      << ") -> " << opts.export_frame_path << "\n";
            if (opts.exit_after_export) {
                state.title_renderer.shutdown();
                state.lyric_renderer.shutdown();
                gr_context.reset();
                return 0;
            }
        }

        if (!gr_context) {
            std::cerr << "Metal device/context initialization failed\n";
            return 2;
        }

        NSApplication* app = [NSApplication sharedApplication];
        [app setActivationPolicy:NSApplicationActivationPolicyRegular];

        KirakaraMetalAppDelegate* delegate = [[KirakaraMetalAppDelegate alloc] init];
        delegate.state = &state;
        delegate.grContext = gr_context.get();
        delegate.device = device;
        delegate.commandQueue = queue;
        app.delegate = delegate;

        [app run];

        state.title_renderer.shutdown();
        state.lyric_renderer.shutdown();
        gr_context.reset();
        return 0;
    }
}
