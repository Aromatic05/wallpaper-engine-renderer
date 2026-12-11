#include "VideoTextureCache.hpp"

#include "Device.hpp"
#include "scene/Image.hpp"
#include "scene/SceneTexture.h"

using namespace wallpaper;
using namespace wallpaper::vulkan;

struct VideoTextureCache::Entry {};

VideoTextureCache::VideoTextureCache(const Device& device, VideoTexturePipelineSettings settings)
    : m_device(device), m_settings(settings) {}

VideoTextureCache::~VideoTextureCache() = default;

ImageSlotsRef VideoTextureCache::Acquire(std::string_view /*key*/,
                                         const SceneTexture& /*tex*/,
                                         std::shared_ptr<Image> /*img*/,
                                         VideoTexturePlaybackState /*initial_state*/) {
    return {};
}

void VideoTextureCache::ApplyPlaybackStates(
    const std::unordered_map<std::string, bool>& /*paused_by_key*/,
    const std::unordered_set<std::string>& /*stopped_keys*/) {}

void VideoTextureCache::SetGlobalPaused(bool /*paused*/) {}

void VideoTextureCache::ApplySeekRequests(
    std::unordered_map<std::string, double>& /*seek_seconds_by_key*/) {}

void VideoTextureCache::Poll() {}
void VideoTextureCache::RecordUploads(vvk::CommandBuffer& /*cmd*/) {}
void VideoTextureCache::Clear() {}
bool VideoTextureCache::Release(std::string_view /*key*/) { return false; }
std::size_t VideoTextureCache::GetTrackedBytes() const { return 0; }
std::size_t VideoTextureCache::GetTrackedEntryCount() const { return 0; }
std::optional<VideoTextureStatus> VideoTextureCache::GetStatus(std::string_view /*key*/) const {
    return std::nullopt;
}
