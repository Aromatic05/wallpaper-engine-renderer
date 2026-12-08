#include "backend/web/internal/cef/helper/AppHandler.hpp"

#include "include/cef_command_line.h"

#include "backend/web/internal/cef/PropertyBridge.hpp"

namespace wallpaper
{
AppHandler::AppHandler() = default;

void AppHandler::appendSwitch(CefRefPtr<CefCommandLine> cmd, const std::string& entry) {
    if (entry.empty()) return;
    const auto pos = entry.find('=');
    if (pos == std::string::npos) {
        cmd->AppendSwitch(entry);
        return;
    }
    cmd->AppendSwitchWithValue(entry.substr(0, pos), entry.substr(pos + 1));
}

void AppHandler::OnBeforeCommandLineProcessing(const CefString&          process_type,
                                               CefRefPtr<CefCommandLine> cmd) {
    // Only tweak the browser process command line. Renderer / utility
    // helpers inherit the relevant switches from the browser anyway.
    if (! process_type.empty()) return;

    // WE web wallpapers are loose directory trees loaded as file:// URLs.
    // Chromium ignores --disable-web-security unless a non-default
    // --user-data-dir is also passed on the command line.
    if (! m_user_data_dir.empty() && ! cmd->HasSwitch("user-data-dir")) {
        cmd->AppendSwitchWithValue("user-data-dir", m_user_data_dir.string());
    }
    cmd->AppendSwitch("allow-file-access-from-files");
    cmd->AppendSwitch("disable-web-security");
    cmd->AppendSwitch("allow-chrome-scheme-url");

    // The `minimal` CEF Linux distribution does not ship the SUID sandbox
    // helper. Match `CefSettings.no_sandbox = true` at the cmdline level
    // so the switch propagates to all child procs.
    cmd->AppendSwitch("no-sandbox");

    cmd->AppendSwitch("off-screen-rendering-enabled");
    cmd->AppendSwitch("shared-texture-enabled");

    std::string features { "AcceleratedVideoDecodeLinuxZeroCopyGL,"
                           "AcceleratedVideoDecodeLinuxGL,"
                           "VaapiIgnoreDriverChecks,"
                           "VaapiOnNvidiaGPUs,"
                           "VaapiVideoDecodeLinuxGL" };
    std::string dis_features;
    if (cmd->HasSwitch("disable-features")) {
        dis_features = cmd->GetSwitchValue("disable-features").ToString();
    }
    if (! dis_features.empty()) dis_features += ",";
    dis_features +=
        "Crashpad,AutofillServerCommunication,HardwareMediaKeyHandling,WebBluetooth,WebUSB";

    // EGL-on-ANGLE by default; we deliberately do NOT enable Vulkan from
    // the CEF side — the page's frames come through OnAcceleratedPaint
    // and are imported into our own Vulkan device in the web backend.
    cmd->AppendSwitchWithValue("use-gl", "angle");
    cmd->AppendSwitchWithValue("use-angle", "gl-egl");
    cmd->AppendSwitchWithValue("use-vulkan", "disabled");
    cmd->AppendSwitch("disable-vulkan-surface");
    dis_features += ",Vulkan,VulkanFromANGLE,DefaultAngleVulkan,SkiaGraphite";

    switch (m_window_system) {
    case WebCefWindowSystem::Wayland:
        cmd->AppendSwitchWithValue("ozone-platform", "wayland");
        break;
    case WebCefWindowSystem::X11:
        cmd->AppendSwitchWithValue("ozone-platform", "x11");
        break;
    case WebCefWindowSystem::Auto:
        cmd->AppendSwitchWithValue("ozone-platform", "wayland");
        break;
    }

    cmd->AppendSwitch("enable-gpu");
    cmd->AppendSwitch("ignore-gpu-blocklist");
    cmd->AppendSwitch("enable-gpu-rasterization");
    cmd->AppendSwitch("enable-gpu-compositing");
    cmd->AppendSwitch("enable-zero-copy");
    cmd->AppendSwitch("enable-accelerated-video-decode");
    cmd->AppendSwitch("enable-native-gpu-memory-buffers");

    if (m_runtime_profile == WebCefRuntimeProfile::Compatibility) {
        dis_features += ",UseSkiaRenderer";
        cmd->AppendSwitch("disable-gpu-vsync");
    } else if (m_runtime_profile == WebCefRuntimeProfile::Debug) {
        cmd->AppendSwitch("enable-logging");
        cmd->AppendSwitchWithValue("log-level", "0");
        cmd->AppendSwitch("disable-background-timer-throttling");
        cmd->AppendSwitch("disable-renderer-backgrounding");
    }

    cmd->AppendSwitchWithValue("enable-features", features);
    cmd->AppendSwitchWithValue("disable-features", dis_features);

    // Autoplay video / audio without user-gesture prompts. WE wallpapers
    // routinely auto-play media on load.
    cmd->AppendSwitchWithValue("autoplay-policy", "no-user-gesture-required");

    // Skip KDE/GNOME password-store probes (kwalletd6 / libsecret /
    // klauncher D-Bus calls). Wallpapers never store credentials.
    cmd->AppendSwitchWithValue("password-store", "basic");

    // Misc.
    cmd->AppendSwitch("no-first-run");
    cmd->AppendSwitch("no-default-browser-check");
    cmd->AppendSwitch("disable-plugins");
    cmd->AppendSwitch("disable-sync");
    cmd->AppendSwitch("disable-translate");
    cmd->AppendSwitch("disable-default-apps");
    cmd->AppendSwitch("disable-extensions");
    cmd->AppendSwitch("disable-client-side-phishing-detection");
    cmd->AppendSwitch("disable-popup-blocking");
    cmd->AppendSwitch("disable-pinch");
    cmd->AppendSwitch("metrics-recording-only");
    cmd->AppendSwitch("disable-component-update");
    cmd->AppendSwitch("disable-session-crashed-bubble");
    cmd->AppendSwitch("disable-search-engine-choice-screen");

    if (m_mute_audio) {
        cmd->AppendSwitch("mute-audio");
    }

    for (const auto& entry : m_extra_switches) {
        appendSwitch(cmd, entry);
    }
}

void AppHandler::OnContextInitialized() {
    // Browser is created from BrowserHost::OpenWallpaper; nothing to do here.
}

void AppHandler::OnContextCreated(CefRefPtr<CefBrowser> /*browser*/, CefRefPtr<CefFrame> frame,
                                  CefRefPtr<CefV8Context> /*context*/) {
    if (! frame || ! frame->IsMain()) return;

    // WE web audio-response API. The page calls wallpaperRegisterAudioListener
    // to subscribe; the browser process feeds samples each tick by invoking
    // __weweb_pushAudio with a 128-float array (64 left + 64 right, 0..1).
    // Installed here so it exists before the page's own scripts run.
    static const char kAudioApi[] =
        "(function(){"
        "  if (window.__weweb_audio_installed) return;"
        "  window.__weweb_audio_installed = true;"
        "  var listeners = [];"
        "  window.wallpaperRegisterAudioListener = function(cb){"
        "    if (typeof cb === 'function') listeners.push(cb);"
        "  };"
        "  window.wallpaperRemoveAudioListener = function(cb){"
        "    var i = listeners.indexOf(cb); if (i >= 0) listeners.splice(i, 1);"
        "  };"
        "  window.__weweb_pushAudio = function(arr){"
        "    for (var i = 0; i < listeners.length; i++){"
        "      try { listeners[i](arr); } catch (e) {}"
        "    }"
        "  };"
        "})();";
    frame->ExecuteJavaScript(kAudioApi, "wallpaper://internal/audio_api.js", 0);

    // WE web media integration APIs (status/properties/playback/thumbnail/timeline).
    // Caches the most recent payload per channel so late-registered listeners
    // immediately receive the current MPRIS media state.
    static const char kMediaApi[] =
        "(function(){"
        "  if (window.__weweb_media_installed) return;"
        "  window.__weweb_media_installed = true;"
        "  var buckets = { status: [], properties: [], playback: [], thumbnail: [], timeline: [] };"
        "  var latest = {};"
        "  function reg(type, cb){"
        "    if (typeof cb !== 'function' || !buckets[type]) return;"
        "    buckets[type].push(cb);"
        "    if (Object.prototype.hasOwnProperty.call(latest, type)) {"
        "      try { cb(latest[type]); } catch (e) {}"
        "    }"
        "  }"
        "  window.wallpaperRegisterMediaStatusListener = function(cb){ reg('status', cb); };"
        "  window.wallpaperRegisterMediaPropertiesListener = function(cb){ reg('properties', cb); };"
        "  window.wallpaperRegisterMediaPlaybackListener = function(cb){ reg('playback', cb); };"
        "  window.wallpaperRegisterMediaThumbnailListener = function(cb){ reg('thumbnail', cb); };"
        "  window.wallpaperRegisterMediaTimelineListener = function(cb){ reg('timeline', cb); };"
        "  window.__weweb_pushMedia = function(type, payload){"
        "    if (!buckets[type]) return;"
        "    latest[type] = payload;"
        "    var list = buckets[type];"
        "    for (var i = 0; i < list.length; i++){"
        "      try { list[i](payload); } catch (e) {}"
        "    }"
        "  };"
        "})();";
    frame->ExecuteJavaScript(kMediaApi, "wallpaper://internal/media_api.js", 0);

    const auto propertyBridge = BuildPropertyListenerBootstrapSnippet();
    if (! propertyBridge.empty()) {
        frame->ExecuteJavaScript(
            propertyBridge, "wallpaper://internal/property_bridge.js", 0);
    }

    // Wallpaper Engine runs web wallpapers on D3D where `mediump`/`lowp` are 32-bit,
    // whereas GLES drivers (e.g. NVIDIA) honour them as 16-bit floats which can
    // overflow to Inf/NaN. Promote them to `highp` only when the context's
    // `MEDIUM_FLOAT` precision is narrower than `HIGH_FLOAT`.
    static const char kShaderPrecision[] =
        "(function(){"
        "  [window.WebGLRenderingContext, window.WebGL2RenderingContext].forEach(function(c){"
        "    if (!c || c.prototype.__weweb_highp) return;"
        "    var original = c.prototype.shaderSource, narrow = new WeakMap();"
        "    function isNarrow(gl){"
        "      if (!narrow.has(gl)){"
        "        var m = gl.getShaderPrecisionFormat(gl.FRAGMENT_SHADER, gl.MEDIUM_FLOAT),"
        "            h = gl.getShaderPrecisionFormat(gl.FRAGMENT_SHADER, gl.HIGH_FLOAT);"
        "        narrow.set(gl, !!m && !!h && h.precision > m.precision);"
        "      }"
        "      return narrow.get(gl);"
        "    }"
        "    c.prototype.shaderSource = function(shader, source){"
        "      if (arguments.length > 1 && isNarrow(this)){"
        "        arguments[1] = String(source).replace(/\\b(?:mediump|lowp)\\b/g, 'highp');"
        "      }"
        "      return original.apply(this, arguments);"
        "    };"
        "    c.prototype.__weweb_highp = true;"
        "  });"
        "})();";
    frame->ExecuteJavaScript(kShaderPrecision, "wallpaper://internal/shader_precision.js", 0);
}
} // namespace wallpaper
