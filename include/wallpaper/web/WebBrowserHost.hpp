#pragma once

#include "wallpaper/web/WebTypes.hpp"
#include "wallpaper/web/WebEngineServices.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace wallpaper
{
// ---------------------------------------------------------------------------
// Wallpaper Engine *web* browser host, CEF-free public interface.
// ---------------------------------------------------------------------------
// The implementation in src/backend/web/internal/cef/helper/BrowserHost.cpp
// owns the CefApp / CefClient / CefBrowser / CefBrowserProcessHandler
// lifecycles. The pImpl keeps CEF's libcef_dll headers off the public
// include surface — the architecture-guard test requires that any
// consumer of include/wallpaper/web/** can compile against this
// header without a CEF binary distribution installed.
//
// Lifecycle (matches the upstream WebViewer pattern):
//
//   host.SetAcceleratedPaintCallback(cb);        // before Init
//   host.Init(opts);
//   host.OpenWallpaper(manifest, workshop_dir, w, h);
//   while (! host.ShouldExit()) { host.Pump(); host.Invalidate(); }
//   host.Shutdown();
class WebBrowserHost {
public:
    struct InitOptions {
        std::filesystem::path resources_dir;           // CEF Resources/
        std::filesystem::path locales_dir;             // CEF Resources/locales/
        std::filesystem::path cache_dir;               // optional CEF disk cache
        std::filesystem::path browser_subprocess_path; // helper executable
        bool                  enable_remote_debugging { false };
        int                   remote_debugging_port { 0 };
        // false ⇒ pass --mute-audio to Chromium so no output device opens.
        bool                     enable_audio { true };
        WebCefRuntimeProfile     runtime_profile { WebCefRuntimeProfile::Default };
        WebCefWindowSystem       preferred_window_system { WebCefWindowSystem::Auto };
        bool                     prefer_accelerated_paint { true };
        std::vector<std::string> extra_command_line_switches;
    };

    WebBrowserHost();
    virtual ~WebBrowserHost();

    WebBrowserHost(const WebBrowserHost&)            = delete;
    WebBrowserHost& operator=(const WebBrowserHost&) = delete;

    // Initialise CEF in the main browser process. Must be called exactly
    // once.
    virtual bool Init(const InitOptions& opts) = 0;

    // Install an accelerated-paint sink. When set BEFORE OpenWallpaper
    // and the host's shared-texture path is honoured by CEF, the host
    // delivers DMA-BUF frames here instead of CPU OnPaint bitmaps.
    // Plane FDs are valid only inside the synchronous call.
    virtual void SetAcceleratedPaintCallback(AcceleratedPaintCallback cb) {
        accelerated_paint_callback_ = std::move(cb);
    }
    virtual void SetSoftwarePaintCallback(SoftwarePaintCallback cb) {
        software_paint_callback_ = std::move(cb);
    }

    // Spawn a windowless (OSR) browser for the wallpaper. The entry
    // HTML is loaded from `workshop_dir / manifest.entry_html`; the
    // manifest's user_props_json is injected on first load. Initial
    // logical size is `width` x `height`; resize via OnResize.
    virtual bool OpenWallpaper(const WebManifestData&       manifest,
                               const std::filesystem::path& workshop_dir, int width,
                               int height) = 0;

    // Close and recreate only the OSR browser while keeping the process-wide CEF runtime alive.
    // Paint callbacks installed before this call determine whether shared-texture output is used.
    virtual bool ReopenWallpaper(const WebManifestData&       manifest,
                                 const std::filesystem::path& workshop_dir, int width, int height) {
        RequestClose();
        return OpenWallpaper(manifest, workshop_dir, width, height);
    }

    // Notify CEF that the host window changed size. Updates GetViewRect
    // so the next OnPaint matches `width` x `height`.
    virtual void OnResize(int width, int height) = 0;

    // Force CEF to repaint the view. CEF's internal pacing in OSR
    // mode can stop emitting OnAcceleratedPaint when nothing on the
    // page appears to require redraw — this kicks it.
    virtual void Invalidate() = 0;

    // Mouse / wheel / key / focus forwarding. Coordinates are in logical
    // pixels matching the GetViewRect rect.
    virtual void OnMouseMove(int x, int y, bool left_down)                               = 0;
    virtual void OnMouseButton(int x, int y, int cef_button, bool down, int click_count) = 0;
    virtual void OnMouseWheel(int x, int y, int delta_x, int delta_y)                    = 0;
    virtual void OnKey(int cef_key_event_type, int native_key_code, int windows_key_code,
                       int modifiers, unsigned int unicode_char)                         = 0;
    virtual void OnFocus(bool gained)                                                    = 0;

    // Pump the CEF message loop once. Caller drives this from their main
    // event loop alongside whatever windowing-system polling they do.
    virtual void Pump() = 0;

    // Hot-reload setting hooks. Safe to call from the same thread that
    // drives Pump (typically the main thread).
    virtual void ApplyVolume(float volume) = 0; // → {audio:{value:v}}
    virtual void SetFrameRate(int fps)     = 0; // CefBrowserHost::SetWindowlessFrameRate
    virtual void SetPaused(bool paused)    = 0; // CefBrowserHost::WasHidden
    virtual void ApplyUserProperty(std::string_view key, std::string_view value_json) = 0;

    // Feed one audio-response frame to the page. `data` is the WE web
    // layout (128 floats: 64 left + 64 right, ~0..1). Dispatched to
    // every wallpaperRegisterAudioListener callback via
    // __weweb_pushAudio. No-op until the page's V8 context exists.
    virtual void PushAudioData(const float* data, std::size_t count) = 0;

    // Forward a media event ("status", "properties", "playback", "thumbnail",
    // "timeline") with a JSON payload to page listeners registered via
    // window.wallpaperRegisterMedia*Listener.
    virtual void PushMediaEvent(std::string_view event_type, std::string_view payload_json) {
        (void)event_type;
        (void)payload_json;
    }

    // True once the browser has been closed (close button, host-driven
    // shutdown, JS-driven close, etc.).
    virtual bool ShouldExit() const = 0;

    // Request that the active browser close gracefully.
    virtual void RequestClose() = 0;

    // Tear down CEF. Safe to call multiple times.
    virtual void Shutdown() = 0;

protected:
    AcceleratedPaintCallback accelerated_paint_callback_;
    SoftwarePaintCallback    software_paint_callback_;
};
} // namespace wallpaper
