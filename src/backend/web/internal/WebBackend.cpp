#include "backend/web/internal/WebBackend.hpp"

#include "backend/web/internal/Manifest.hpp"
#include "backend/web/internal/BrowserHostLoader.hpp"
#include "backend/web/internal/WebFrameSwapchain.hpp"
#include "backend/web/internal/WebRenderPlan.hpp"

#include "wallpaper/scene/WESceneContract.hpp"
#include "wallpaper/web/WebBrowserHost.hpp"
#include "wallpaper/web/WebOutputBinding.hpp"
#include "wallpaper/web/WebTypes.hpp"

#include <drm/drm_fourcc.h>
#include <nlohmann/json.hpp>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <cmath>
#include <utility>

namespace wallpaper
{
namespace
{
std::filesystem::path WorkshopDirFromSourceUri(const std::string& uri) {
    // The Wallpaper Engine convention for web wallpapers is that
    // `source.uri` is the workshop dir and the entry HTML lives at
    // <workshop>/project.json:file. We do not strip a trailing slash.
    return std::filesystem::path(uri);
}

std::uint32_t WebDrmFourcc(DmaBufFormat format) {
    switch (format) {
    case DmaBufFormat::BGRA8_UNORM: return DRM_FORMAT_ARGB8888;
    case DmaBufFormat::RGBA8_UNORM: return DRM_FORMAT_ABGR8888;
    }
    return 0;
}

std::uint64_t WebDrmModifier(std::uint64_t modifier) {
    return modifier == DRM_FORMAT_MOD_INVALID ? static_cast<std::uint64_t>(DRM_FORMAT_MOD_LINEAR)
                                              : modifier;
}

bool ConsumerMayAcceptWebDmabuf(const RenderInitInfo& info) {
    if (! info.consumer_dmabuf_formats_known) return true;
    return std::any_of(info.consumer_dmabuf_formats.begin(),
                       info.consumer_dmabuf_formats.end(),
                       [](const DmabufFormatModifier& format) {
                           return format.fourcc == DRM_FORMAT_ARGB8888 ||
                                  format.fourcc == DRM_FORMAT_ABGR8888;
                       });
}

bool ConsumerAcceptsWebDmabuf(const RenderInitInfo& info, const DmaBufFrame& frame) {
    if (! info.consumer_dmabuf_formats_known) return true;
    return SupportsDmabufFormat(
        info.consumer_dmabuf_formats, WebDrmFourcc(frame.format), WebDrmModifier(frame.modifier));
}

bool IsWebMediaEnabled(const MediaState& state) {
    return state.playbackState != 0 || ! state.title.empty() || ! state.artist.empty() ||
           state.hasThumbnail;
}

std::string RgbFloatToHex(const std::array<float, 3>& rgb) {
    auto to_u8 = [](float v) -> unsigned {
        const float clamped = std::clamp(v, 0.0f, 1.0f);
        return static_cast<unsigned>(std::lround(clamped * 255.0f));
    };
    char buf[16];
    std::snprintf(buf, sizeof(buf), "#%02x%02x%02x", to_u8(rgb[0]), to_u8(rgb[1]), to_u8(rgb[2]));
    return std::string(buf);
}
} // namespace

WebBackend::WebBackend(const BackendContext& context, std::shared_ptr<WebEngineServices> services)
    : m_context(context),
      m_services(services ? std::move(services) : CreateDefaultWebEngineServices()),
      m_sharedState(std::make_shared<SharedState>()) {
    // The RenderPlan's bind lambda captures a weak ref to the shared
    // state and a raw ref to the backend. When the OutputController
    // calls bindOutput(target), we stash the WebOutputBinding and
    // advance readiness. The actual CEF init lives in start() so the
    // C ABI can pre-bind before any browser is up.
    auto weakSharedState = std::weak_ptr<SharedState>(m_sharedState);
    auto plan =
        std::make_shared<WebRenderPlan>([this, weakSharedState](const OutputTarget& target) {
            auto shared = weakSharedState.lock();
            if (! shared) {
                return Result<void>::failure(ResultCode::InvalidState,
                                             "web backend was destroyed before bind");
            }
            auto binding = std::dynamic_pointer_cast<WebOutputBinding>(target.binding);
            if (! binding) {
                return Result<void>::failure(ResultCode::InvalidArgument,
                                             "web render plan requires a WebOutputBinding");
            }
            const auto& nextRenderInfo          = binding->renderInitInfo();
            const bool  consumerMayAcceptDmabuf = ConsumerMayAcceptWebDmabuf(nextRenderInfo);
            if (nextRenderInfo.export_mode == ExternalFrameExportMode::DMA_BUF &&
                ! consumerMayAcceptDmabuf && ! nextRenderInfo.allow_shm_fallback) {
                return Result<void>::failure(
                    ResultCode::NotSupported,
                    "web backend has no CEF DMA-BUF format accepted by the consumer");
            }
            if (m_started) {
                if (nextRenderInfo.export_mode == ExternalFrameExportMode::DMA_BUF &&
                    ! nextRenderInfo.allow_shm_fallback) {
                    m_forceSoftwarePaint = false;
                }
                const bool nextAcceleratedPaint =
                    nextRenderInfo.export_mode == ExternalFrameExportMode::DMA_BUF &&
                    consumerMayAcceptDmabuf && ! m_forceSoftwarePaint;
                if (nextAcceleratedPaint != m_acceleratedPaintActive) {
                    if (! nextAcceleratedPaint) m_forceSoftwarePaint = true;
                    m_browserRestartRequested.store(true);
                }
            }
            if (m_renderBinding) m_renderBinding->attachSwapchain(nullptr);
            m_frameSwapchain.reset();
            m_renderBinding           = std::move(binding);
            const auto& renderInfo    = m_renderBinding->renderInitInfo();
            m_softwareFallbackEnabled = renderInfo.export_mode == ExternalFrameExportMode::SHM ||
                                        renderInfo.allow_shm_fallback;
            m_reportedUnsupportedAcceleratedFormat = false;
            m_frameSwapchain =
                std::make_unique<WebFrameSwapchain>(renderInfo.width, renderInfo.height);
            m_renderBinding->attachSwapchain(m_frameSwapchain.get());
            if (m_browserHost) {
                m_browserHost->OnResize(renderInfo.width, renderInfo.height);
            }
            shared->outputBound.store(true);
            shared->outputStateChanged.store(true);
            if (shared->readyState.load() == BackendReadyState::Loaded) {
                shared->readyState.store(BackendReadyState::OutputReady);
                shared->contentStateChanged.store(true);
            }
            return Result<void>::success();
        });
    m_outputSource = std::make_unique<WebOutputSource>(plan);
}

WebBackend::~WebBackend() {
    if (m_browserHost) m_browserHost->Shutdown();
}

BackendType WebBackend::type() const { return BackendType::Web; }

BackendCapabilities WebBackend::capabilities() const {
    BackendCapabilities capabilities;
    capabilities.supportsProperties = true;
    capabilities.supportsInput      = true;
    return capabilities;
}

Result<void> WebBackend::load(const WallpaperSource& source) {
    m_sharedState->readyState.store(BackendReadyState::Loading);
    m_sharedState->outputBound.store(false);
    m_sharedState->contentStateChanged.store(true);
    m_sharedState->outputStateChanged.store(false);
    m_sharedState->frameRequested.store(false);
    m_sharedState->acceleratedFrameSeen.store(false);
    m_reportedSoftwareFallbackUnsupported  = false;
    m_reportedMissingAcceleratedFrames     = false;
    m_reportedUnsupportedAcceleratedFormat = false;
    m_started                              = false;
    m_acceleratedPaintActive               = false;
    m_forceSoftwarePaint                   = false;
    m_browserRestartRequested.store(false);
    m_forceSoftwareRestartRequested.store(false);
    m_softwareFallbackEnabled        = false;
    m_updatesWithoutAcceleratedFrame = 0;

    m_workshopDir = WorkshopDirFromSourceUri(source.uri);
    auto manifest = web::LoadWebManifest(m_workshopDir);
    if (! manifest) {
        m_sharedState->readyState.store(BackendReadyState::Error);
        appendDiagnostic(DiagnosticSeverity::Error,
                         "web backend could not parse workshop project.json");
        return Result<void>::failure(ResultCode::InvalidArgument,
                                     "web backend: LoadWebManifest returned no manifest");
    }
    m_manifest = std::make_shared<WebManifestData>(std::move(*manifest));

    for (const auto& [name, value] : source.initialProperties) {
        auto propertyResult = setProperty(name, value);
        if (! propertyResult) {
            m_sharedState->readyState.store(BackendReadyState::Error);
            return propertyResult;
        }
    }

    m_sharedState->readyState.store(BackendReadyState::Loaded);
    return Result<void>::success();
}

bool WebBackend::ensureBrowserHostReady() {
    if (m_browserHost) return true;
    auto browserHostResult = CreateWebBrowserHostRuntime();
    if (! browserHostResult) {
        appendDiagnostic(DiagnosticSeverity::Error, browserHostResult.error().message);
        return false;
    }
    m_browserHost = std::move(browserHostResult.value());
    return m_browserHost != nullptr;
}

Result<void> WebBackend::validateSubprocessPath(const std::filesystem::path& path) {
    if (path.empty()) {
        appendDiagnostic(DiagnosticSeverity::Error, "CEF subprocess helper not found: empty path");
        return Result<void>::failure(ResultCode::NotFound, "CEF subprocess helper not found");
    }

    std::error_code ec;
    if (! std::filesystem::exists(path, ec) || ec) {
        appendDiagnostic(DiagnosticSeverity::Error,
                         "CEF subprocess helper not found: " + path.string());
        return Result<void>::failure(ResultCode::NotFound,
                                     "CEF subprocess helper not found: " + path.string());
    }

    if (! std::filesystem::is_regular_file(path, ec) || ec) {
        appendDiagnostic(DiagnosticSeverity::Error,
                         "CEF subprocess helper is not a regular file: " + path.string());
        return Result<void>::failure(ResultCode::InvalidArgument,
                                     "CEF subprocess helper is not a regular file: " +
                                         path.string());
    }

    return Result<void>::success();
}

std::pair<int, int> WebBackend::resolveInputPixels(const InputEvent& event) const {
    int width  = 1;
    int height = 1;
    if (m_renderBinding) {
        width  = std::max(1, static_cast<int>(m_renderBinding->renderInitInfo().width));
        height = std::max(1, static_cast<int>(m_renderBinding->renderInitInfo().height));
    }

    const auto scale_axis = [](double value, int extent) {
        if (value >= 0.0 && value <= 1.0) {
            return static_cast<int>(std::lround(value * static_cast<double>(extent)));
        }
        return static_cast<int>(std::lround(value));
    };

    int x = scale_axis(event.pointerX, width);
    int y = scale_axis(event.pointerY, height);
    x     = std::clamp(x, 0, width > 0 ? width - 1 : 0);
    y     = std::clamp(y, 0, height > 0 ? height - 1 : 0);
    return { x, y };
}

void WebBackend::configurePaintCallbacks(bool acceleratedPaint) {
    if (acceleratedPaint) {
        m_browserHost->SetAcceleratedPaintCallback([this](const DmaBufFrame& frame) {
            if (! m_frameSwapchain || ! m_renderBinding) return;
            if (! ConsumerAcceptsWebDmabuf(m_renderBinding->renderInitInfo(), frame)) {
                const bool fallbackAllowed = m_renderBinding->renderInitInfo().allow_shm_fallback;
                if (! m_reportedUnsupportedAcceleratedFormat) {
                    m_reportedUnsupportedAcceleratedFormat = true;
                    appendDiagnostic(fallbackAllowed ? DiagnosticSeverity::Warning
                                                     : DiagnosticSeverity::Error,
                                     fallbackAllowed ? "web backend rejected a CEF DMA-BUF "
                                                       "format/modifier not advertised by "
                                                       "the consumer; restarting with SHM output"
                                                     : "web backend rejected a CEF DMA-BUF "
                                                       "format/modifier not advertised by "
                                                       "the consumer and SHM fallback is disabled");
                }
                if (fallbackAllowed) {
                    m_forceSoftwareRestartRequested.store(true);
                } else {
                    m_sharedState->readyState.store(BackendReadyState::Error);
                    m_sharedState->contentStateChanged.store(true);
                }
                return;
            }
            if (! m_frameSwapchain->publishFrame(frame)) {
                appendDiagnostic(DiagnosticSeverity::Warning,
                                 "web backend failed to publish accelerated paint frame");
                ++m_consecutiveAcceleratedPublishFailures;
                if (m_softwareFallbackEnabled && m_consecutiveAcceleratedPublishFailures >= 3) {
                    appendDiagnostic(DiagnosticSeverity::Warning,
                                     "web backend hit repeated DMA-BUF publish failures; "
                                     "falling back to CPU OnPaint/SHM output");
                    m_forceSoftwareRestartRequested.store(true);
                }
                return;
            }
            m_consecutiveAcceleratedPublishFailures = 0;
            m_sharedState->acceleratedFrameSeen.store(true);
            m_updatesWithoutAcceleratedFrame = 0;
            m_sharedState->frameRequested.store(true);
        });
    } else {
        m_browserHost->SetAcceleratedPaintCallback({});
    }
    m_browserHost->SetSoftwarePaintCallback(
        [this](const void* buffer, int width, int height, int stride_bytes) {
            if (! m_softwareFallbackEnabled) {
                if (m_reportedSoftwareFallbackUnsupported) return;
                m_reportedSoftwareFallbackUnsupported = true;
                appendDiagnostic(DiagnosticSeverity::Warning,
                                 "web backend received CPU paint frame (" + std::to_string(width) +
                                     "x" + std::to_string(height) +
                                     ") but SHM/software fallback is disabled");
                return;
            }
            if (! m_frameSwapchain) return;
            if (! m_frameSwapchain->publishFrame(
                    buffer,
                    static_cast<std::uint32_t>(std::max(width, 0)),
                    static_cast<std::uint32_t>(std::max(height, 0)),
                    static_cast<std::uint32_t>(std::max(stride_bytes, 0)))) {
                appendDiagnostic(DiagnosticSeverity::Warning,
                                 "web backend failed to publish software paint frame");
                return;
            }
            if (! m_reportedSoftwareFallbackUnsupported) {
                m_reportedSoftwareFallbackUnsupported = true;
                appendDiagnostic(DiagnosticSeverity::Warning,
                                 "web backend received CPU paint frame (" + std::to_string(width) +
                                     "x" + std::to_string(height) +
                                     ") and exported it through SHM fallback");
            }
            m_sharedState->frameRequested.store(true);
        });
}

Result<void> WebBackend::start() {
    if (m_started) return Result<void>::success();
    if (! m_manifest) {
        return Result<void>::failure(ResultCode::InvalidState,
                                     "web backend has no loaded manifest");
    }
    if (! ensureBrowserHostReady()) {
        return Result<void>::failure(ResultCode::InternalError,
                                     "web backend BrowserHost allocation failed");
    }

    WebBrowserHost::InitOptions opts {};
    opts.resources_dir               = m_services->provideCefResourcesDir();
    opts.locales_dir                 = m_services->provideCefLocalesDir();
    opts.cache_dir                   = m_services->provideCefCacheDir();
    opts.browser_subprocess_path     = m_services->provideCefSubprocessPath();
    opts.enable_audio                = ! m_services->audioMuted();
    opts.runtime_profile             = m_services->runtimeProfile();
    opts.preferred_window_system     = m_services->preferredWindowSystem();
    opts.extra_command_line_switches = m_services->extraCommandLineSwitches();
    auto helperPathResult            = validateSubprocessPath(opts.browser_subprocess_path);
    if (! helperPathResult) {
        return helperPathResult;
    }

    int                     width              = 1280;
    int                     height             = 720;
    ExternalFrameExportMode export_mode        = ExternalFrameExportMode::DMA_BUF;
    bool                    allow_shm_fallback = false;
    if (m_renderBinding) {
        width              = m_renderBinding->renderInitInfo().width;
        height             = m_renderBinding->renderInitInfo().height;
        export_mode        = m_renderBinding->renderInitInfo().export_mode;
        allow_shm_fallback = m_renderBinding->renderInitInfo().allow_shm_fallback;
    }
    const bool consumerMayAcceptDmabuf =
        ! m_renderBinding || ConsumerMayAcceptWebDmabuf(m_renderBinding->renderInitInfo());
    if (export_mode == ExternalFrameExportMode::DMA_BUF && ! consumerMayAcceptDmabuf &&
        ! allow_shm_fallback) {
        return Result<void>::failure(
            ResultCode::NotSupported,
            "web backend has no CEF DMA-BUF format accepted by the consumer");
    }
    m_softwareFallbackEnabled = export_mode == ExternalFrameExportMode::SHM || allow_shm_fallback;
    opts.prefer_accelerated_paint = export_mode == ExternalFrameExportMode::DMA_BUF &&
                                    consumerMayAcceptDmabuf && ! m_forceSoftwarePaint;
    configurePaintCallbacks(opts.prefer_accelerated_paint);
    if (! m_browserHost->Init(opts)) {
        return Result<void>::failure(ResultCode::InternalError, "CefInitialize failed");
    }

    if (! m_browserHost->OpenWallpaper(*m_manifest, m_workshopDir, width, height)) {
        return Result<void>::failure(ResultCode::InternalError, "CEF CreateBrowser failed");
    }
    m_browserHost->SetFrameRate(m_fps);
    m_browserHost->ApplyVolume(m_muted ? 0.0f : m_volume);
    if (m_audioSamples && ! m_audioSamples->empty()) {
        m_browserHost->PushAudioData(m_audioSamples->data(), m_audioSamples->size());
    }
    if (m_mediaState) {
        pushMediaState(*m_mediaState, true);
    }

    m_sharedState->readyState.store(BackendReadyState::OutputReady);
    m_sharedState->contentStateChanged.store(true);
    m_sharedState->frameRequested.store(false);
    m_updatesWithoutAcceleratedFrame = 0;
    m_paused                         = false;
    m_started                        = true;
    m_acceleratedPaintActive         = opts.prefer_accelerated_paint;
    return Result<void>::success();
}

Result<void> WebBackend::pause() {
    if (m_browserHost) m_browserHost->SetPaused(true);
    m_paused = true;
    return Result<void>::success();
}

Result<void> WebBackend::resume() {
    if (m_browserHost) m_browserHost->SetPaused(false);
    m_paused = false;
    return Result<void>::success();
}

Result<void> WebBackend::stop() {
    if (m_browserHost) {
        m_browserHost->RequestClose();
        m_browserHost->Shutdown();
    }
    m_browserHost.reset();
    if (m_renderBinding) m_renderBinding->attachSwapchain(nullptr);
    m_frameSwapchain.reset();
    m_sharedState->readyState.store(BackendReadyState::Idle);
    m_sharedState->outputBound.store(false);
    m_sharedState->frameRequested.store(false);
    m_sharedState->acceleratedFrameSeen.store(false);
    m_paused                 = false;
    m_started                = false;
    m_acceleratedPaintActive = false;
    m_dispatchedMediaState.reset();
    m_forceSoftwarePaint     = false;
    m_browserRestartRequested.store(false);
    m_forceSoftwareRestartRequested.store(false);
    m_reportedSoftwareFallbackUnsupported = false;
    m_reportedMissingAcceleratedFrames    = false;
    m_updatesWithoutAcceleratedFrame      = 0;
    return Result<void>::success();
}

Result<void> WebBackend::setProperty(std::string_view name, PropertyValue value) {
    if (name == WE_SCENE_PROPERTY_VOLUME) {
        if (const auto* v = std::get_if<float>(&value)) {
            m_volume = std::clamp(*v, 0.0f, 1.0f);
            if (m_browserHost) m_browserHost->ApplyVolume(m_muted ? 0.0f : m_volume);
            return Result<void>::success();
        }
    } else if (name == WE_SCENE_PROPERTY_FPS) {
        if (const auto* v = std::get_if<std::int32_t>(&value)) {
            m_fps = *v;
            if (m_browserHost) m_browserHost->SetFrameRate(m_fps);
            return Result<void>::success();
        }
    } else if (name == WE_SCENE_PROPERTY_MUTED) {
        if (const auto* v = std::get_if<bool>(&value)) {
            m_muted = *v;
            if (m_browserHost) m_browserHost->ApplyVolume(m_muted ? 0.0f : m_volume);
            return Result<void>::success();
        }
    } else if (name == WE_SCENE_PROPERTY_AUDIO_SAMPLES) {
        if (const auto* object = std::get_if<PropertyObject>(&value); object && *object) {
            m_audioSamples = std::static_pointer_cast<std::vector<float>>(*object);
            if (m_browserHost && m_audioSamples && ! m_audioSamples->empty()) {
                m_browserHost->PushAudioData(m_audioSamples->data(), m_audioSamples->size());
            }
            return Result<void>::success();
        }
    } else if (name == WE_SCENE_PROPERTY_MEDIA_STATE) {
        if (const auto* object = std::get_if<PropertyObject>(&value); object && *object) {
            m_mediaState = std::static_pointer_cast<MediaState>(*object);
            if (m_browserHost && m_mediaState) {
                pushMediaState(*m_mediaState, ! m_dispatchedMediaState.has_value());
            }
            return Result<void>::success();
        }
    } else if (name == WE_SCENE_PROPERTY_SPEED) {
        return Result<void>::failure(ResultCode::NotSupported,
                                     "web backend does not support playback speed");
    } else if (name == WE_SCENE_PROPERTY_FILLMODE || name == WE_SCENE_PROPERTY_MEDIA_STATE) {
        return Result<void>::failure(ResultCode::NotSupported,
                                     "web backend does not support scene-only runtime properties");
    } else if (name == WE_SCENE_PROPERTY_ASSETS) {
        return Result<void>::failure(ResultCode::NotSupported,
                                     "web backend does not support setting assets");
    } else if (name == WE_SCENE_PROPERTY_SOURCE) {
        return Result<void>::failure(ResultCode::NotSupported,
                                     "web backend does not support source reload");
    }
    return Result<void>::failure(ResultCode::NotSupported,
                                 "web backend received unknown property: " + std::string(name));
}

Result<void> WebBackend::sendInput(const InputEvent& event) {
    if (! m_browserHost) {
        return Result<void>::failure(ResultCode::InvalidState, "web backend has no BrowserHost");
    }
    const auto [px, py] = resolveInputPixels(event);
    switch (event.type) {
    case InputEventType::PointerMove:
        m_browserHost->OnMouseMove(px, py, /*left_down=*/false);
        return Result<void>::success();
    case InputEventType::PointerDown:
        m_browserHost->OnMouseMove(px, py, /*left_down=*/true);
        m_browserHost->OnMouseButton(px,
                                     py,
                                     std::clamp(event.button, 0, 2),
                                     /*down=*/true,
                                     /*click_count=*/1);
        return Result<void>::success();
    case InputEventType::PointerUp:
        m_browserHost->OnMouseMove(px, py, /*left_down=*/false);
        m_browserHost->OnMouseButton(px,
                                     py,
                                     std::clamp(event.button, 0, 2),
                                     /*down=*/false,
                                     /*click_count=*/1);
        return Result<void>::success();
    case InputEventType::PointerWheel:
        m_browserHost->OnMouseWheel(px, py, event.wheelDeltaX, event.wheelDeltaY);
        return Result<void>::success();
    case InputEventType::KeyDown:
        m_browserHost->OnKey(/*cef_key_event_type=*/0,
                             event.nativeKeyCode != 0 ? event.nativeKeyCode : event.keyCode,
                             event.keyCode,
                             event.modifiers,
                             event.unicodeChar);
        return Result<void>::success();
    case InputEventType::KeyUp:
        m_browserHost->OnKey(/*cef_key_event_type=*/2,
                             event.nativeKeyCode != 0 ? event.nativeKeyCode : event.keyCode,
                             event.keyCode,
                             event.modifiers,
                             event.unicodeChar);
        return Result<void>::success();
    case InputEventType::FocusGained: m_browserHost->OnFocus(true); return Result<void>::success();
    case InputEventType::FocusLost: m_browserHost->OnFocus(false); return Result<void>::success();
    case InputEventType::Custom:
        return Result<void>::failure(ResultCode::NotSupported,
                                     "web backend does not support custom input payloads");
    }
    return Result<void>::failure(ResultCode::NotSupported, "unknown input event type");
}

Result<void> WebBackend::reopenBrowserHost() {
    if (! m_browserHost || ! m_manifest || ! m_renderBinding) {
        return Result<void>::failure(ResultCode::InvalidState,
                                     "web backend cannot reopen an uninitialized browser");
    }
    const auto& renderInfo       = m_renderBinding->renderInitInfo();
    const bool  acceleratedPaint = renderInfo.export_mode == ExternalFrameExportMode::DMA_BUF &&
                                   ConsumerMayAcceptWebDmabuf(renderInfo) && ! m_forceSoftwarePaint;
    configurePaintCallbacks(acceleratedPaint);
    if (! m_browserHost->ReopenWallpaper(
            *m_manifest, m_workshopDir, renderInfo.width, renderInfo.height)) {
        return Result<void>::failure(ResultCode::InternalError,
                                     "CEF browser reopen failed during output renegotiation");
    }
    m_browserHost->SetFrameRate(m_fps);
    m_browserHost->ApplyVolume(m_muted ? 0.0f : m_volume);
    if (m_audioSamples && ! m_audioSamples->empty()) {
        m_browserHost->PushAudioData(m_audioSamples->data(), m_audioSamples->size());
    }
    if (m_mediaState) {
        pushMediaState(*m_mediaState, true);
    }
    m_browserHost->SetPaused(m_paused);
    m_acceleratedPaintActive = acceleratedPaint;
    m_sharedState->acceleratedFrameSeen.store(false);
    m_updatesWithoutAcceleratedFrame = 0;
    m_consecutiveAcceleratedPublishFailures = 0;
    return Result<void>::success();
}

Result<void> WebBackend::update() {
    if (m_forceSoftwareRestartRequested.exchange(false)) {
        m_forceSoftwarePaint = true;
        m_browserRestartRequested.store(true);
    }
    if (m_browserRestartRequested.exchange(false)) {
        auto restartResult = reopenBrowserHost();
        if (! restartResult) {
            m_sharedState->readyState.store(BackendReadyState::Error);
            m_sharedState->contentStateChanged.store(true);
            return restartResult;
        }
    }
    if (m_browserHost) {
        if (! m_paused) {
            m_browserHost->Invalidate();
            if (m_acceleratedPaintActive && ! m_sharedState->acceleratedFrameSeen.load() &&
                ! m_reportedMissingAcceleratedFrames) {
                ++m_updatesWithoutAcceleratedFrame;
                if (m_updatesWithoutAcceleratedFrame >= kMissingAcceleratedFrameWarningUpdates) {
                    m_reportedMissingAcceleratedFrames = true;
                    appendDiagnostic(
                        DiagnosticSeverity::Warning,
                        "web backend has not received any accelerated paint frames after " +
                            std::to_string(kMissingAcceleratedFrameWarningUpdates) +
                            (m_softwareFallbackEnabled
                                 ? " update cycles; switching to software paint"
                                 : " update cycles; SHM fallback is disabled"));
                    if (m_softwareFallbackEnabled) {
                        m_forceSoftwareRestartRequested.store(true);
                    }
                }
            }
        }
        m_browserHost->Pump();
    }
    return Result<void>::success();
}

Result<bool> WebBackend::produceFrame() {
    return Result<bool>::success(m_sharedState->frameRequested.exchange(false));
}

Result<OutputSource*> WebBackend::acquireOutput() {
    return Result<OutputSource*>::success(&*m_outputSource);
}

Result<FrameLifecycle> WebBackend::tick() {
    FrameLifecycle lifecycle;
    lifecycle.contentStateChanged = m_sharedState->contentStateChanged.exchange(false);
    lifecycle.outputStateChanged  = m_sharedState->outputStateChanged.exchange(false);
    auto frameResult              = produceFrame();
    if (! frameResult) {
        return Result<FrameLifecycle>(frameResult.error());
    }
    lifecycle.frameRequested = frameResult.value();
    return Result<FrameLifecycle>::success(std::move(lifecycle));
}

BackendReadyState WebBackend::readyState() const { return m_sharedState->readyState.load(); }

void WebBackend::notifyOutputBound() {
    m_sharedState->outputBound.store(true);
    m_sharedState->outputStateChanged.store(true);
    if (m_sharedState->readyState.load() == BackendReadyState::Loaded) {
        m_sharedState->readyState.store(BackendReadyState::OutputReady);
        m_sharedState->contentStateChanged.store(true);
    }
}

OutputSource& WebBackend::outputSource() { return *m_outputSource; }

DiagnosticsSnapshot WebBackend::diagnostics() const { return m_diagnostics; }

void WebBackend::testSetBrowserHost(std::shared_ptr<WebBrowserHost> host) {
    m_browserHost = std::move(host);
}

void WebBackend::appendDiagnostic(DiagnosticSeverity severity, std::string message) {
    m_diagnostics.append(severity, "backend.web", std::move(message));
}

void WebBackend::pushMediaState(const MediaState& state, bool force_all) {
    if (! m_browserHost) return;

    const bool  prev_present = m_dispatchedMediaState.has_value();
    const auto& prev         = m_dispatchedMediaState;

    const bool status_changed =
        force_all || ! prev_present || IsWebMediaEnabled(*prev) != IsWebMediaEnabled(state);
    if (status_changed) {
        nlohmann::json payload = { { "enabled", IsWebMediaEnabled(state) } };
        m_browserHost->PushMediaEvent("status", payload.dump());
    }

    const bool properties_changed =
        force_all || ! prev_present || prev->title != state.title || prev->artist != state.artist ||
        prev->subTitle != state.subTitle || prev->albumTitle != state.albumTitle ||
        prev->albumArtist != state.albumArtist || prev->genres != state.genres ||
        prev->contentType != state.contentType;
    if (properties_changed) {
        nlohmann::json payload = {
            { "title", state.title },
            { "artist", state.artist },
            { "subTitle", state.subTitle },
            { "albumTitle", state.albumTitle },
            { "albumArtist", state.albumArtist },
            { "genres", state.genres },
            { "contentType", state.contentType },
        };
        m_browserHost->PushMediaEvent("properties", payload.dump());
    }

    const bool playback_changed =
        force_all || ! prev_present || prev->playbackState != state.playbackState;
    if (playback_changed) {
        nlohmann::json payload = { { "state", state.playbackState } };
        m_browserHost->PushMediaEvent("playback", payload.dump());
    }

    const bool thumbnail_changed =
        force_all || ! prev_present || prev->hasThumbnail != state.hasThumbnail ||
        prev->primaryColor != state.primaryColor || prev->secondaryColor != state.secondaryColor ||
        prev->tertiaryColor != state.tertiaryColor || prev->textColor != state.textColor ||
        prev->highContrastColor != state.highContrastColor;
    if (thumbnail_changed) {
        nlohmann::json payload = {
            { "thumbnail", "" },
            { "primaryColor", RgbFloatToHex(state.primaryColor) },
            { "secondaryColor", RgbFloatToHex(state.secondaryColor) },
            { "tertiaryColor", RgbFloatToHex(state.tertiaryColor) },
            { "textColor", RgbFloatToHex(state.textColor) },
            { "highContrastColor", RgbFloatToHex(state.highContrastColor) },
        };
        m_browserHost->PushMediaEvent("thumbnail", payload.dump());
    }

    m_dispatchedMediaState = state;
}
} // namespace wallpaper
