#include "VideoTextureCache.hpp"

#include "Device.hpp"
#include "TextureCache.hpp"
#include "scene/Image.hpp"
#include "scene/SceneTexture.h"
#include "utils/Logging.h"

namespace wallpaper::vulkan
{

struct VideoTextureCache::Entry {};

VideoTextureCache::VideoTextureCache(const Device& device, VideoTexturePipelineSettings settings)
    : m_device(device), m_settings(settings) {}

VideoTextureCache::~VideoTextureCache() = default;

ImageSlotsRef VideoTextureCache::Acquire(std::string_view key,
                                         const SceneTexture&,
                                         std::shared_ptr<Image>,
                                         VideoTexturePlaybackState) {
    LOG_INFO("VideoTextureCache(Win32): embedded video texture '%.*s' not yet decoded via Media Foundation",
             static_cast<int>(key.size()),
             key.data());
    return {};
}

void VideoTextureCache::ApplyPlaybackStates(const std::unordered_map<std::string, bool>&,
                                            const std::unordered_set<std::string>&) {}

void VideoTextureCache::SetGlobalPaused(bool paused) { m_globally_paused = paused; }

void VideoTextureCache::ApplySeekRequests(std::unordered_map<std::string, double>& seek_seconds_by_key) {
    seek_seconds_by_key.clear();
}

void VideoTextureCache::Poll() {}

void VideoTextureCache::RecordUploads(vvk::CommandBuffer&) {}

void VideoTextureCache::Clear() { m_entries.clear(); }

bool VideoTextureCache::Release(std::string_view) { return false; }

std::size_t VideoTextureCache::GetTrackedBytes() const { return 0; }

std::size_t VideoTextureCache::GetTrackedEntryCount() const { return 0; }

std::optional<VideoTextureStatus> VideoTextureCache::GetStatus(std::string_view) const {
    return std::nullopt;
}

VideoTextureCache::Entry*       VideoTextureCache::find(std::string_view) { return nullptr; }
const VideoTextureCache::Entry* VideoTextureCache::find(std::string_view) const { return nullptr; }
void                            VideoTextureCache::allocateCmd() {}
bool                            VideoTextureCache::ensureCpuStaging(Entry&) { return false; }
bool                            VideoTextureCache::startPipelineOnce(Entry&) { return false; }
bool                            VideoTextureCache::startPipeline(Entry&) { return false; }
bool                            VideoTextureCache::fallbackPipeline(Entry&, std::string_view) { return false; }
void                            VideoTextureCache::stopPipeline(Entry&) {}
bool                            VideoTextureCache::restartPipeline(Entry&) { return false; }
bool                            VideoTextureCache::loopPipeline(Entry&) { return false; }
bool                            VideoTextureCache::applyPipelinePlaybackState(Entry&) { return false; }
bool                            VideoTextureCache::setPaused(Entry&, bool) { return false; }
bool                            VideoTextureCache::stopPlayback(Entry&) { return false; }
bool                            VideoTextureCache::seekTo(Entry&, double) { return false; }
bool                            VideoTextureCache::uploadSample(Entry&, ::GstSample*) { return false; }

} // namespace wallpaper::vulkan
