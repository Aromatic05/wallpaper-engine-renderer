#import "VideoTextureCache.hpp"

#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>

#include "Device.hpp"
#include "TextureCache.hpp"
#include "scene/Image.hpp"
#include "scene/SceneTexture.h"
#include "utils/Logging.h"
#include "vulkan/Util.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace wallpaper;
using namespace wallpaper::vulkan;

namespace
{

std::atomic<uint64_t> g_temp_video_seq { 0 };

std::optional<VmaImageParameters> CreateVideoImage(const Device& device,
                                                   uint32_t width,
                                                   uint32_t height,
                                                   const TextureSample& sample,
                                                   VkFormat format) {
    VmaImageParameters image;
    do {
        VkSamplerCreateInfo sampler_info {
            .sType                   = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .pNext                   = nullptr,
            .magFilter               = ToVkType(sample.magFilter),
            .minFilter               = ToVkType(sample.minFilter),
            .mipmapMode              = VK_SAMPLER_MIPMAP_MODE_LINEAR,
            .addressModeU            = ToVkType(sample.wrapS),
            .addressModeV            = ToVkType(sample.wrapT),
            .addressModeW            = ToVkType(sample.wrapT),
            .anisotropyEnable        = false,
            .maxAnisotropy           = 1.0f,
            .compareEnable           = false,
            .compareOp               = VK_COMPARE_OP_NEVER,
            .minLod                  = 0.0f,
            .maxLod                  = 1.0f,
            .borderColor             = VK_BORDER_COLOR_INT_OPAQUE_BLACK,
            .unnormalizedCoordinates = false,
        };
        VkImageCreateInfo info {
            .sType                 = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .pNext                 = nullptr,
            .imageType             = VK_IMAGE_TYPE_2D,
            .format                = format,
            .extent                = VkExtent3D { width, height, 1 },
            .mipLevels             = 1,
            .arrayLayers           = 1,
            .samples               = VK_SAMPLE_COUNT_1_BIT,
            .tiling                = VK_IMAGE_TILING_OPTIMAL,
            .usage                 = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT,
            .sharingMode           = VK_SHARING_MODE_EXCLUSIVE,
            .queueFamilyIndexCount = 0,
            .initialLayout         = VK_IMAGE_LAYOUT_UNDEFINED,
        };
        image.extent = info.extent;

        VmaAllocationCreateInfo vma_info {};
        vma_info.usage = VMA_MEMORY_USAGE_GPU_ONLY;
        VVK_CHECK_ACT(break, vvk::CreateImage(device.vma_allocator(), info, vma_info, image.handle));

        VkImageViewCreateInfo view_info {
            .sType    = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
            .pNext    = nullptr,
            .image    = *image.handle,
            .viewType = VK_IMAGE_VIEW_TYPE_2D,
            .format   = format,
            .subresourceRange =
                VkImageSubresourceRange {
                    .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
                    .baseMipLevel   = 0,
                    .levelCount     = 1,
                    .baseArrayLayer = 0,
                    .layerCount     = 1,
                },
        };
        VVK_CHECK_ACT(break, device.handle().CreateImageView(view_info, image.view));
        VVK_CHECK_ACT(break, device.handle().CreateSampler(sampler_info, image.sampler));
        return image;
    } while (false);
    return std::nullopt;
}

VkResult TransitionImageLayout(const vvk::Queue& queue,
                               vvk::CommandBuffer& cmd,
                               const ImageParameters& image,
                               VkImageLayout old_layout,
                               VkImageLayout new_layout) {
    VkResult result;
    do {
        result = cmd.Begin(VkCommandBufferBeginInfo {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
            .pNext = nullptr,
            .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
        });
        if (result != VK_SUCCESS) break;

        VkImageMemoryBarrier barrier {
            .sType            = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .pNext            = nullptr,
            .oldLayout        = old_layout,
            .newLayout        = new_layout,
            .image            = image.handle,
            .subresourceRange =
                VkImageSubresourceRange {
                    .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
                    .baseMipLevel   = 0,
                    .levelCount     = 1,
                    .baseArrayLayer = 0,
                    .layerCount     = 1,
                },
        };
        barrier.srcAccessMask = old_layout == VK_IMAGE_LAYOUT_UNDEFINED
            ? VkAccessFlags {}
            : VkAccessFlags(VK_ACCESS_MEMORY_READ_BIT);
        barrier.dstAccessMask = new_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
            ? VkAccessFlags(VK_ACCESS_SHADER_READ_BIT)
            : VkAccessFlags(VK_ACCESS_TRANSFER_WRITE_BIT);
        cmd.PipelineBarrier(old_layout == VK_IMAGE_LAYOUT_UNDEFINED ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT
                                                                    : VK_PIPELINE_STAGE_TRANSFER_BIT,
                            new_layout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
                                ? VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT
                                : VK_PIPELINE_STAGE_TRANSFER_BIT,
                            VK_DEPENDENCY_BY_REGION_BIT,
                            barrier);

        result = cmd.End();
        if (result != VK_SUCCESS) break;

        VkSubmitInfo submit {
            .sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO,
            .pNext              = nullptr,
            .commandBufferCount = 1,
            .pCommandBuffers    = cmd.address(),
        };
        result = queue.Submit(submit);
    } while (false);
    return result;
}

} // namespace

struct VideoTextureCache::Entry {
    std::string        key;
    std::string        temp_path;
    uint32_t           width { 1 };
    uint32_t           height { 1 };
    VmaImageParameters image;
    VmaBufferParameters staging;
    uint8_t*           staging_mapped { nullptr };

    std::mutex              mutex;
    std::condition_variable cv;
    std::vector<uint8_t>    pending_frame;
    bool                    has_pending_frame { false };
    bool                    first_frame_ready { false };
    bool                    stop_requested { false };
    bool                    paused { false };
    bool                    stopped { false };
    bool                    global_paused { false };
    bool                    pipeline_failed { false };
    bool                    seek_requested { false };
    double                  seek_target_seconds { 0.0 };
    uint64_t                loop_count { 0 };
    uint64_t                uploaded_sample_count { 0 };

    std::thread decode_thread;

    ~Entry() {
        {
            std::lock_guard<std::mutex> lock { mutex };
            stop_requested = true;
        }
        cv.notify_all();
        if (decode_thread.joinable()) {
            decode_thread.join();
        }
        if (staging_mapped != nullptr && staging.handle) {
            staging.handle.UnMapMemory();
            staging_mapped = nullptr;
        }
        if (! temp_path.empty()) {
            ::unlink(temp_path.c_str());
        }
    }

    void RunDecodeLoop() {
        @autoreleasepool {
            NSURL* fileURL = [NSURL fileURLWithPath:[NSString stringWithUTF8String:temp_path.c_str()]];
            AVURLAsset* asset = [AVURLAsset URLAssetWithURL:fileURL options:nil];
            NSArray<AVAssetTrack*>* tracks = [asset tracksWithMediaType:AVMediaTypeVideo];
            if (tracks.count == 0) {
                LOG_ERROR("VideoTextureCacheMac: no video track in '%s'", key.c_str());
                std::lock_guard<std::mutex> lock { mutex };
                pipeline_failed   = true;
                first_frame_ready = true;
                cv.notify_all();
                return;
            }
            AVAssetTrack* videoTrack = tracks[0];

            NSDictionary* outputSettings = @{
                (NSString*)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_32BGRA),
                (NSString*)kCVPixelBufferWidthKey : @(width),
                (NSString*)kCVPixelBufferHeightKey : @(height),
            };

            auto createReaderAt = [&](double startSeconds) -> std::pair<AVAssetReader*, AVAssetReaderTrackOutput*> {
                NSError* err = nil;
                AVAssetReader* reader = [AVAssetReader assetReaderWithAsset:asset error:&err];
                if (reader == nil || err != nil) {
                    LOG_ERROR("VideoTextureCacheMac: AVAssetReader init failed for '%s': %s",
                              key.c_str(),
                              err ? [[err localizedDescription] UTF8String] : "unknown");
                    return { nil, nil };
                }
                if (startSeconds > 0.0) {
                    CMTime start = CMTimeMakeWithSeconds(startSeconds, 600);
                    reader.timeRange = CMTimeRangeMake(start, kCMTimePositiveInfinity);
                }
                AVAssetReaderTrackOutput* output =
                    [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:videoTrack
                                                               outputSettings:outputSettings];
                output.alwaysCopiesSampleData = NO;
                if (! [reader canAddOutput:output]) {
                    LOG_ERROR("VideoTextureCacheMac: cannot add track output for '%s'", key.c_str());
                    return { nil, nil };
                }
                [reader addOutput:output];
                if (! [reader startReading]) {
                    LOG_ERROR("VideoTextureCacheMac: startReading failed for '%s': %s",
                              key.c_str(),
                              reader.error ? [[reader.error localizedDescription] UTF8String]
                                           : "unknown");
                    return { nil, nil };
                }
                return { reader, output };
            };

            AVAssetReader*            reader = nil;
            AVAssetReaderTrackOutput* output = nil;
            std::tie(reader, output)         = createReaderAt(0.0);
            if (reader == nil || output == nil) {
                std::lock_guard<std::mutex> lock { mutex };
                pipeline_failed   = true;
                first_frame_ready = true;
                cv.notify_all();
                return;
            }

            auto   playback_anchor = std::chrono::steady_clock::now();
            double first_pts_sec   = -1.0;

            for (;;) {
                double pending_seek = -1.0;
                {
                    std::unique_lock<std::mutex> lock { mutex };
                    cv.wait(lock, [&]() {
                        return stop_requested || seek_requested ||
                               (! paused && ! stopped && ! global_paused) || ! first_frame_ready;
                    });
                    if (stop_requested) break;
                    if (seek_requested) {
                        pending_seek   = std::max(0.0, seek_target_seconds);
                        seek_requested = false;
                    }
                }

                if (pending_seek >= 0.0) {
                    [reader cancelReading];
                    std::tie(reader, output) = createReaderAt(pending_seek);
                    if (reader == nil || output == nil) break;
                    playback_anchor = std::chrono::steady_clock::now();
                    first_pts_sec   = -1.0;
                }

                @autoreleasepool {
                    CMSampleBufferRef sample = [output copyNextSampleBuffer];
                    if (sample == nullptr) {
                        if (reader.status == AVAssetReaderStatusCompleted) {
                            {
                                std::lock_guard<std::mutex> lock { mutex };
                                ++loop_count;
                            }
                            std::tie(reader, output) = createReaderAt(0.0);
                            if (reader == nil || output == nil) break;
                            playback_anchor = std::chrono::steady_clock::now();
                            first_pts_sec   = -1.0;
                            continue;
                        }
                        if (reader.status == AVAssetReaderStatusFailed) {
                            LOG_ERROR("VideoTextureCacheMac: reader failed for '%s': %s",
                                      key.c_str(),
                                      reader.error ? [[reader.error localizedDescription] UTF8String]
                                                   : "unknown");
                            std::lock_guard<std::mutex> lock { mutex };
                            pipeline_failed   = true;
                            first_frame_ready = true;
                            cv.notify_all();
                            break;
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                        continue;
                    }

                    CMTime pts = CMSampleBufferGetPresentationTimeStamp(sample);
                    double pts_sec = CMTIME_IS_VALID(pts) ? CMTimeGetSeconds(pts) : 0.0;
                    if (first_pts_sec < 0.0) {
                        first_pts_sec   = pts_sec;
                        playback_anchor = std::chrono::steady_clock::now();
                    } else {
                        const double target_elapsed = std::max(0.0, pts_sec - first_pts_sec);
                        const auto   target_time =
                            playback_anchor +
                            std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                                std::chrono::duration<double>(target_elapsed));
                        std::unique_lock<std::mutex> lock { mutex };
                        cv.wait_until(lock, target_time, [&]() {
                            return stop_requested || seek_requested;
                        });
                        if (stop_requested) {
                            CFRelease(sample);
                            break;
                        }
                        if (seek_requested) {
                            CFRelease(sample);
                            continue;
                        }
                    }

                    CVImageBufferRef imgBuf = CMSampleBufferGetImageBuffer(sample);
                    if (imgBuf != nullptr) {
                        CVPixelBufferLockBaseAddress(imgBuf, kCVPixelBufferLock_ReadOnly);
                        const size_t  src_w   = CVPixelBufferGetWidth(imgBuf);
                        const size_t  src_h   = CVPixelBufferGetHeight(imgBuf);
                        const size_t  src_bpr = CVPixelBufferGetBytesPerRow(imgBuf);
                        const auto*   src     = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddress(imgBuf));
                        const size_t  dst_bpr = static_cast<size_t>(width) * 4u;
                        const size_t  copy_w  = std::min<size_t>(src_w, width) * 4u;
                        const size_t  copy_h  = std::min<size_t>(src_h, height);

                        if (src != nullptr && copy_w > 0 && copy_h > 0) {
                            std::lock_guard<std::mutex> lock { mutex };
                            if (pending_frame.size() != dst_bpr * height) {
                                pending_frame.assign(dst_bpr * height, 0);
                            }
                            if (src_bpr == dst_bpr && copy_w == dst_bpr && copy_h == height) {
                                std::memcpy(pending_frame.data(), src, dst_bpr * height);
                            } else {
                                for (size_t y = 0; y < copy_h; ++y) {
                                    std::memcpy(
                                        pending_frame.data() + y * dst_bpr, src + y * src_bpr, copy_w);
                                }
                            }
                            has_pending_frame = true;
                            first_frame_ready = true;
                            cv.notify_all();
                        }
                        CVPixelBufferUnlockBaseAddress(imgBuf, kCVPixelBufferLock_ReadOnly);
                    }
                    CFRelease(sample);
                }
            }

            if (reader != nil) {
                [reader cancelReading];
            }
        }
    }
};

VideoTextureCache::VideoTextureCache(const Device& device, VideoTexturePipelineSettings settings)
    : m_device(device), m_settings(settings) {}

VideoTextureCache::~VideoTextureCache() { Clear(); }

void VideoTextureCache::allocateCmd() {
    if (m_cmd) return;
    const auto& pool = m_device.cmd_pool();
    VVK_CHECK(pool.Allocate(1, VK_COMMAND_BUFFER_LEVEL_PRIMARY, m_cmds));
    m_cmd = vvk::CommandBuffer(m_cmds[0], m_device.handle().Dispatch());
}

VideoTextureCache::Entry* VideoTextureCache::find(std::string_view key) {
    for (auto& e : m_entries) {
        if (e->key == key) return e.get();
    }
    return nullptr;
}

const VideoTextureCache::Entry* VideoTextureCache::find(std::string_view key) const {
    for (const auto& e : m_entries) {
        if (e->key == key) return e.get();
    }
    return nullptr;
}

ImageSlotsRef VideoTextureCache::Acquire(std::string_view key,
                                         const SceneTexture& texture,
                                         std::shared_ptr<Image> image,
                                         VideoTexturePlaybackState initial_state) {
    if (auto* existing = find(key)) {
        {
            std::lock_guard<std::mutex> lock { existing->mutex };
            existing->stopped = (initial_state == VideoTexturePlaybackState::Stopped);
            existing->paused  = (initial_state == VideoTexturePlaybackState::Paused);
        }
        existing->cv.notify_all();
        ImageSlotsRef ref;
        ref.slots.push_back(ImageParameters(existing->image));
        return ref;
    }

    if (image == nullptr || image->slots.empty() || image->slots[0].mipmaps.empty() ||
        image->slots[0].mipmaps[0].data == nullptr) {
        LOG_ERROR("VideoTextureCacheMac: video texture '%.*s' missing embedded payload",
                  static_cast<int>(key.size()),
                  key.data());
        return {};
    }

    auto entry  = std::make_unique<Entry>();
    entry->key.assign(key);
    entry->width = static_cast<uint32_t>(std::max(
        1, texture.mapWidth > 0 ? texture.mapWidth
                                : (texture.width > 0 ? texture.width : image->slots[0].width)));
    entry->height = static_cast<uint32_t>(std::max(
        1, texture.mapHeight > 0 ? texture.mapHeight
                                 : (texture.height > 0 ? texture.height : image->slots[0].height)));

    // Write embedded MP4 payload to a private temp file for AVAssetReader.
    const auto& encoded = image->slots[0].mipmaps[0];
    @autoreleasepool {
        NSString* tmpDir = NSTemporaryDirectory();
        uint64_t  seq    = g_temp_video_seq.fetch_add(1, std::memory_order_relaxed);
        NSString* fname =
            [NSString stringWithFormat:@"we-vtex-%d-%llu.mp4",
                                       static_cast<int>(::getpid()),
                                       static_cast<unsigned long long>(seq)];
        NSString* fullPath = [tmpDir stringByAppendingPathComponent:fname];
        entry->temp_path   = [fullPath UTF8String];

        NSData* data = [NSData dataWithBytesNoCopy:encoded.data.get()
                                            length:static_cast<NSUInteger>(encoded.size)
                                      freeWhenDone:NO];
        NSError* writeErr = nil;
        if (! [data writeToFile:fullPath options:NSDataWritingAtomic error:&writeErr]) {
            LOG_ERROR("VideoTextureCacheMac: failed to write temp mp4 '%s': %s",
                      entry->temp_path.c_str(),
                      writeErr ? [[writeErr localizedDescription] UTF8String] : "unknown");
            return {};
        }
    }

    if (auto opt = CreateVideoImage(
            m_device, entry->width, entry->height, texture.sample, VK_FORMAT_B8G8R8A8_UNORM);
        opt.has_value()) {
        entry->image = std::move(opt.value());
    } else {
        LOG_ERROR("VideoTextureCacheMac: CreateVideoImage failed for '%s'", entry->key.c_str());
        return {};
    }

    const size_t staging_bytes = static_cast<size_t>(entry->width) * entry->height * 4u;
    if (! CreateStagingBuffer(m_device.vma_allocator(), staging_bytes, entry->staging)) {
        LOG_ERROR("VideoTextureCacheMac: CreateStagingBuffer failed for '%s'", entry->key.c_str());
        return {};
    }
    void* mapped = nullptr;
    if (entry->staging.handle.MapMemory(&mapped) != VK_SUCCESS || mapped == nullptr) {
        LOG_ERROR("VideoTextureCacheMac: MapMemory failed for '%s'", entry->key.c_str());
        return {};
    }
    entry->staging_mapped = static_cast<uint8_t*>(mapped);
    std::memset(entry->staging_mapped, 0, staging_bytes);
    (void)vmaFlushAllocation(
        m_device.vma_allocator(), entry->staging.handle.Allocation(), 0, staging_bytes);

    if (! m_cmd) allocateCmd();
    if (TransitionImageLayout(m_device.graphics_queue().handle,
                              m_cmd,
                              ImageParameters(entry->image),
                              VK_IMAGE_LAYOUT_UNDEFINED,
                              VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) != VK_SUCCESS) {
        LOG_ERROR("VideoTextureCacheMac: TransitionImageLayout failed for '%s'",
                  entry->key.c_str());
        return {};
    }
    VVK_CHECK(m_device.handle().WaitIdle());

    entry->global_paused = m_globally_paused;
    entry->stopped       = (initial_state == VideoTexturePlaybackState::Stopped);
    entry->paused        = (initial_state == VideoTexturePlaybackState::Paused);

    Entry* raw_entry = entry.get();
    entry->decode_thread = std::thread([raw_entry]() { raw_entry->RunDecodeLoop(); });

    // Wait briefly for frame 0 so the very first rendered frame already has real video pixels.
    {
        std::unique_lock<std::mutex> lock { entry->mutex };
        entry->cv.wait_for(lock, std::chrono::milliseconds(500), [&]() {
            return entry->first_frame_ready || entry->pipeline_failed;
        });
    }

    LOG_INFO("VideoTextureCacheMac: started AVAssetReader for '%s' (%ux%u)",
             entry->key.c_str(),
             entry->width,
             entry->height);

    m_entries.emplace_back(std::move(entry));
    ImageSlotsRef ref;
    ref.slots.push_back(ImageParameters(m_entries.back()->image));
    return ref;
}

void VideoTextureCache::ApplyPlaybackStates(
    const std::unordered_map<std::string, bool>& paused_by_key,
    const std::unordered_set<std::string>& stopped_keys) {
    for (auto& entry : m_entries) {
        bool changed = false;
        {
            std::lock_guard<std::mutex> lock { entry->mutex };
            const bool next_stopped = stopped_keys.count(entry->key) != 0;
            const auto pit          = paused_by_key.find(entry->key);
            const bool next_paused  = pit != paused_by_key.end() ? pit->second : false;
            if (entry->stopped != next_stopped || entry->paused != next_paused) {
                entry->stopped = next_stopped;
                entry->paused  = next_paused;
                changed        = true;
            }
        }
        if (changed) entry->cv.notify_all();
    }
}

void VideoTextureCache::SetGlobalPaused(bool paused) {
    m_globally_paused = paused;
    for (auto& entry : m_entries) {
        {
            std::lock_guard<std::mutex> lock { entry->mutex };
            entry->global_paused = paused;
        }
        entry->cv.notify_all();
    }
}

void VideoTextureCache::ApplySeekRequests(
    std::unordered_map<std::string, double>& seek_seconds_by_key) {
    for (auto& [key, seconds] : seek_seconds_by_key) {
        if (auto* entry = find(key)) {
            {
                std::lock_guard<std::mutex> lock { entry->mutex };
                entry->seek_target_seconds = seconds;
                entry->seek_requested      = true;
            }
            entry->cv.notify_all();
        }
    }
    seek_seconds_by_key.clear();
}

void VideoTextureCache::Poll() {}

void VideoTextureCache::RecordUploads(vvk::CommandBuffer& cmd) {
    for (auto& entry_ptr : m_entries) {
        auto& entry = *entry_ptr;
        bool  has_frame = false;
        {
            std::lock_guard<std::mutex> lock { entry.mutex };
            if (entry.has_pending_frame && entry.staging_mapped != nullptr &&
                entry.pending_frame.size() == entry.staging.req_size) {
                std::memcpy(
                    entry.staging_mapped, entry.pending_frame.data(), entry.pending_frame.size());
                entry.has_pending_frame = false;
                ++entry.uploaded_sample_count;
                has_frame = true;
            }
        }
        if (! has_frame) continue;

        (void)vmaFlushAllocation(
            m_device.vma_allocator(), entry.staging.handle.Allocation(), 0, entry.staging.req_size);

        VkImageMemoryBarrier to_transfer {
            .sType            = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .pNext            = nullptr,
            .srcAccessMask    = VK_ACCESS_SHADER_READ_BIT,
            .dstAccessMask    = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout        = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            .newLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .image            = *entry.image.handle,
            .subresourceRange =
                VkImageSubresourceRange {
                    .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
                    .baseMipLevel   = 0,
                    .levelCount     = 1,
                    .baseArrayLayer = 0,
                    .layerCount     = 1,
                },
        };
        cmd.PipelineBarrier(VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                            VK_PIPELINE_STAGE_TRANSFER_BIT,
                            VK_DEPENDENCY_BY_REGION_BIT,
                            to_transfer);

        VkBufferImageCopy copy {
            .bufferOffset      = 0,
            .bufferRowLength   = entry.width,
            .bufferImageHeight = entry.height,
            .imageSubresource =
                VkImageSubresourceLayers {
                    .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
                    .mipLevel       = 0,
                    .baseArrayLayer = 0,
                    .layerCount     = 1,
                },
            .imageOffset = VkOffset3D { 0, 0, 0 },
            .imageExtent = VkExtent3D { entry.width, entry.height, 1 },
        };
        cmd.CopyBufferToImage(
            *entry.staging.handle, *entry.image.handle, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, copy);

        VkImageMemoryBarrier to_shader {
            .sType            = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER,
            .pNext            = nullptr,
            .srcAccessMask    = VK_ACCESS_TRANSFER_WRITE_BIT,
            .dstAccessMask    = VK_ACCESS_SHADER_READ_BIT,
            .oldLayout        = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            .newLayout        = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            .image            = *entry.image.handle,
            .subresourceRange =
                VkImageSubresourceRange {
                    .aspectMask     = VK_IMAGE_ASPECT_COLOR_BIT,
                    .baseMipLevel   = 0,
                    .levelCount     = 1,
                    .baseArrayLayer = 0,
                    .layerCount     = 1,
                },
        };
        cmd.PipelineBarrier(VK_PIPELINE_STAGE_TRANSFER_BIT,
                            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                            VK_DEPENDENCY_BY_REGION_BIT,
                            to_shader);
    }
}

void VideoTextureCache::Clear() {
    if (! m_entries.empty()) {
        (void)m_device.handle().WaitIdle();
        m_entries.clear();
    }
}

bool VideoTextureCache::Release(std::string_view key) {
    for (auto it = m_entries.begin(); it != m_entries.end(); ++it) {
        if ((*it)->key == key) {
            (void)m_device.handle().WaitIdle();
            m_entries.erase(it);
            return true;
        }
    }
    return false;
}

std::size_t VideoTextureCache::GetTrackedBytes() const {
    std::size_t total = 0;
    for (const auto& entry : m_entries) {
        total += static_cast<std::size_t>(entry->width) * entry->height * 4u * 2u;
    }
    return total;
}

std::size_t VideoTextureCache::GetTrackedEntryCount() const { return m_entries.size(); }

std::optional<VideoTextureStatus> VideoTextureCache::GetStatus(std::string_view key) const {
    const auto* entry = find(key);
    if (entry == nullptr) return std::nullopt;
    std::lock_guard<std::mutex> lock { const_cast<std::mutex&>(entry->mutex) };
    return VideoTextureStatus {
        .pipeline_mode         = VideoTexturePipelineMode::CpuRgba,
        .pipeline_failed       = entry->pipeline_failed,
        .paused                = entry->paused,
        .stopped               = entry->stopped,
        .upload_pending        = entry->has_pending_frame,
        .loop_count            = entry->loop_count,
        .uploaded_sample_count = entry->uploaded_sample_count,
    };
}
