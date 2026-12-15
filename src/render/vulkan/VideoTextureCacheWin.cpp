#include "VideoTextureCache.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <propvarutil.h>
#include <wrl/client.h>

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
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace wallpaper;
using namespace wallpaper::vulkan;
using Microsoft::WRL::ComPtr;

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

bool WriteTempVideoFile(const uint8_t* data, size_t size, std::wstring& out_path) {
    wchar_t tmp_dir[MAX_PATH] {};
    DWORD   dir_len = ::GetTempPathW(MAX_PATH, tmp_dir);
    if (dir_len == 0 || dir_len >= MAX_PATH) return false;

    const uint64_t seq = g_temp_video_seq.fetch_add(1, std::memory_order_relaxed);
    out_path = std::wstring(tmp_dir) + L"we-vtex-" + std::to_wstring(::GetCurrentProcessId()) +
               L"-" + std::to_wstring(seq) + L".mp4";

    HANDLE h = ::CreateFileW(
        out_path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;

    size_t written_total = 0;
    bool   ok            = true;
    while (written_total < size) {
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(size - written_total, 1u << 24));
        DWORD       wrote = 0;
        if (! ::WriteFile(h, data + written_total, chunk, &wrote, nullptr) || wrote == 0) {
            ok = false;
            break;
        }
        written_total += wrote;
    }
    ::CloseHandle(h);
    if (! ok) {
        ::DeleteFileW(out_path.c_str());
        out_path.clear();
    }
    return ok;
}

void SeekSourceReader(IMFSourceReader* reader, double seconds) {
    if (reader == nullptr) return;
    PROPVARIANT var;
    ::PropVariantInit(&var);
    var.vt            = VT_I8;
    var.hVal.QuadPart = static_cast<LONGLONG>(std::max(0.0, seconds) * 10000000.0);
    (void)reader->SetCurrentPosition(GUID_NULL, var);
    ::PropVariantClear(&var);
}

} // namespace

struct VideoTextureCache::Entry {
    std::string        key;
    std::wstring       temp_path;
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
            ::DeleteFileW(temp_path.c_str());
        }
    }

    void RunDecodeLoop() {
        const HRESULT co_hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool    co_ok = SUCCEEDED(co_hr);
        const HRESULT mf_hr = ::MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET);
        const bool    mf_ok = SUCCEEDED(mf_hr);
        struct Guard {
            bool co;
            bool mf;
            ~Guard() {
                if (mf) ::MFShutdown();
                if (co) ::CoUninitialize();
            }
        } guard { co_ok, mf_ok };

        auto fail_pipeline = [&](const char* reason, HRESULT hr) {
            LOG_ERROR("VideoTextureCache(Win32): %s for '%s' (hr=0x%08lx)",
                      reason,
                      key.c_str(),
                      static_cast<unsigned long>(hr));
            std::lock_guard<std::mutex> lock { mutex };
            pipeline_failed   = true;
            first_frame_ready = true;
            cv.notify_all();
        };

        if (! mf_ok) {
            fail_pipeline("MFStartup failed", mf_hr);
            return;
        }

        ComPtr<IMFAttributes> attrs;
        HRESULT               hr = ::MFCreateAttributes(attrs.GetAddressOf(), 2);
        if (FAILED(hr)) {
            fail_pipeline("MFCreateAttributes failed", hr);
            return;
        }
        (void)attrs->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);

        ComPtr<IMFSourceReader> reader;
        hr = ::MFCreateSourceReaderFromURL(temp_path.c_str(), attrs.Get(), reader.GetAddressOf());
        if (FAILED(hr) || ! reader) {
            fail_pipeline("MFCreateSourceReaderFromURL failed", hr);
            return;
        }

        (void)reader->SetStreamSelection(MF_SOURCE_READER_ALL_STREAMS, FALSE);
        hr = reader->SetStreamSelection(MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
        if (FAILED(hr)) {
            fail_pipeline("SetStreamSelection(video) failed", hr);
            return;
        }

        ComPtr<IMFMediaType> out_type;
        hr = ::MFCreateMediaType(out_type.GetAddressOf());
        if (FAILED(hr)) {
            fail_pipeline("MFCreateMediaType failed", hr);
            return;
        }
        (void)out_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        (void)out_type->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        hr = reader->SetCurrentMediaType(
            MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, out_type.Get());
        if (FAILED(hr)) {
            fail_pipeline("SetCurrentMediaType(RGB32) failed", hr);
            return;
        }

        uint32_t src_w = width;
        uint32_t src_h = height;
        int32_t  default_stride = static_cast<int32_t>(width * 4u);
        auto     refresh_media_info = [&]() {
            ComPtr<IMFMediaType> cur;
            if (SUCCEEDED(reader->GetCurrentMediaType(
                    MF_SOURCE_READER_FIRST_VIDEO_STREAM, cur.GetAddressOf())) &&
                cur) {
                UINT32 w = 0, h = 0;
                if (SUCCEEDED(::MFGetAttributeSize(cur.Get(), MF_MT_FRAME_SIZE, &w, &h)) &&
                    w > 0 && h > 0) {
                    src_w = w;
                    src_h = h;
                }
                UINT32 stride_u32 = 0;
                if (SUCCEEDED(cur->GetUINT32(MF_MT_DEFAULT_STRIDE, &stride_u32))) {
                    default_stride = static_cast<int32_t>(stride_u32);
                } else {
                    default_stride = static_cast<int32_t>(src_w * 4u);
                }
            }
        };
        refresh_media_info();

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
                SeekSourceReader(reader.Get(), pending_seek);
                playback_anchor = std::chrono::steady_clock::now();
                first_pts_sec   = -1.0;
            }

            DWORD            stream_idx = 0;
            DWORD            flags      = 0;
            LONGLONG         timestamp  = 0;
            ComPtr<IMFSample> sample;
            hr = reader->ReadSample(MF_SOURCE_READER_FIRST_VIDEO_STREAM,
                                    0,
                                    &stream_idx,
                                    &flags,
                                    &timestamp,
                                    sample.GetAddressOf());
            if (FAILED(hr)) {
                fail_pipeline("ReadSample failed", hr);
                break;
            }
            if ((flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED) != 0) {
                refresh_media_info();
            }
            if ((flags & MF_SOURCE_READERF_ENDOFSTREAM) != 0) {
                {
                    std::lock_guard<std::mutex> lock { mutex };
                    ++loop_count;
                }
                SeekSourceReader(reader.Get(), 0.0);
                playback_anchor = std::chrono::steady_clock::now();
                first_pts_sec   = -1.0;
                continue;
            }
            if (! sample) {
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
                continue;
            }

            const double pts_sec = static_cast<double>(timestamp) / 10000000.0;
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
                if (stop_requested) break;
                if (seek_requested) continue;
            }

            ComPtr<IMFMediaBuffer> buf;
            if (FAILED(sample->ConvertToContiguousBuffer(buf.GetAddressOf())) || ! buf) {
                continue;
            }

            BYTE*   raw_ptr    = nullptr;
            DWORD   cur_len    = 0;
            LONG    pitch      = default_stride;
            bool    locked_2d  = false;
            ComPtr<IMF2DBuffer> buf2d;
            if (SUCCEEDED(buf.As(&buf2d)) && buf2d &&
                SUCCEEDED(buf2d->Lock2D(&raw_ptr, &pitch))) {
                locked_2d = true;
            } else if (SUCCEEDED(buf->Lock(&raw_ptr, nullptr, &cur_len))) {
                if (pitch == 0) pitch = static_cast<LONG>(src_w * 4u);
                if (pitch < 0 && cur_len >= static_cast<DWORD>(std::abs(pitch)) * src_h) {
                    raw_ptr += static_cast<size_t>(std::abs(pitch)) * (src_h - 1);
                }
            }

            if (raw_ptr != nullptr && src_w > 0 && src_h > 0) {
                const size_t dst_bpr = static_cast<size_t>(width) * 4u;
                std::lock_guard<std::mutex> lock { mutex };
                if (pending_frame.size() != dst_bpr * height) {
                    pending_frame.assign(dst_bpr * height, 0);
                }
                for (uint32_t y = 0; y < height; ++y) {
                    const uint32_t sy =
                        (src_h == height) ? y : static_cast<uint32_t>((uint64_t(y) * src_h) / height);
                    const uint8_t* srow = raw_ptr + static_cast<ptrdiff_t>(sy) * pitch;
                    uint8_t*       drow = pending_frame.data() + static_cast<size_t>(y) * dst_bpr;
                    if (src_w == width) {
                        std::memcpy(drow, srow, dst_bpr);
                        for (uint32_t x = 0; x < width; ++x) {
                            drow[x * 4 + 3] = 255;
                        }
                    } else {
                        for (uint32_t x = 0; x < width; ++x) {
                            const uint32_t sx =
                                static_cast<uint32_t>((uint64_t(x) * src_w) / width);
                            drow[x * 4 + 0] = srow[sx * 4 + 0];
                            drow[x * 4 + 1] = srow[sx * 4 + 1];
                            drow[x * 4 + 2] = srow[sx * 4 + 2];
                            drow[x * 4 + 3] = 255;
                        }
                    }
                }
                has_pending_frame = true;
                first_frame_ready = true;
                cv.notify_all();
            }

            if (locked_2d) {
                (void)buf2d->Unlock2D();
            } else if (raw_ptr != nullptr) {
                (void)buf->Unlock();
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
        LOG_ERROR("VideoTextureCache(Win32): video texture '%.*s' missing embedded payload",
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

    const auto& encoded = image->slots[0].mipmaps[0];
    if (! WriteTempVideoFile(encoded.data.get(), encoded.size, entry->temp_path)) {
        LOG_ERROR("VideoTextureCache(Win32): failed to write temp video file for '%s'",
                  entry->key.c_str());
        return {};
    }

    if (auto opt = CreateVideoImage(
            m_device, entry->width, entry->height, texture.sample, VK_FORMAT_B8G8R8A8_UNORM);
        opt.has_value()) {
        entry->image = std::move(opt.value());
    } else {
        LOG_ERROR("VideoTextureCache(Win32): CreateVideoImage failed for '%s'", entry->key.c_str());
        return {};
    }

    const size_t staging_bytes = static_cast<size_t>(entry->width) * entry->height * 4u;
    if (! CreateStagingBuffer(m_device.vma_allocator(), staging_bytes, entry->staging)) {
        LOG_ERROR("VideoTextureCache(Win32): CreateStagingBuffer failed for '%s'",
                  entry->key.c_str());
        return {};
    }
    void* mapped = nullptr;
    if (entry->staging.handle.MapMemory(&mapped) != VK_SUCCESS || mapped == nullptr) {
        LOG_ERROR("VideoTextureCache(Win32): MapMemory failed for '%s'", entry->key.c_str());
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
        LOG_ERROR("VideoTextureCache(Win32): TransitionImageLayout failed for '%s'",
                  entry->key.c_str());
        return {};
    }
    VVK_CHECK(m_device.handle().WaitIdle());

    entry->global_paused = m_globally_paused;
    entry->stopped       = (initial_state == VideoTexturePlaybackState::Stopped);
    entry->paused        = (initial_state == VideoTexturePlaybackState::Paused);

    Entry* raw_entry     = entry.get();
    entry->decode_thread = std::thread([raw_entry]() { raw_entry->RunDecodeLoop(); });

    {
        std::unique_lock<std::mutex> lock { entry->mutex };
        entry->cv.wait_for(lock, std::chrono::milliseconds(500), [&]() {
            return entry->first_frame_ready || entry->pipeline_failed;
        });
    }

    LOG_INFO("VideoTextureCache(Win32): started Media Foundation reader for '%s' (%ux%u)",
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
        auto& entry     = *entry_ptr;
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
        cmd.CopyBufferToImage(*entry.staging.handle,
                              *entry.image.handle,
                              VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                              copy);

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

void VideoTextureCache::Clear() { m_entries.clear(); }

bool VideoTextureCache::Release(std::string_view key) {
    auto it = std::find_if(
        m_entries.begin(), m_entries.end(), [key](const auto& e) { return e->key == key; });
    if (it == m_entries.end()) return false;
    m_entries.erase(it);
    return true;
}

std::size_t VideoTextureCache::GetTrackedBytes() const {
    std::size_t total = 0;
    for (const auto& e : m_entries) {
        total += static_cast<std::size_t>(e->width) * e->height * 4u;
        total += e->staging.req_size;
    }
    return total;
}

std::size_t VideoTextureCache::GetTrackedEntryCount() const { return m_entries.size(); }

std::optional<VideoTextureStatus> VideoTextureCache::GetStatus(std::string_view key) const {
    const auto* e = find(key);
    if (e == nullptr) return std::nullopt;
    std::lock_guard<std::mutex> lock { const_cast<Entry*>(e)->mutex };
    VideoTextureStatus          status;
    status.pipeline_mode         = VideoTexturePipelineMode::CpuRgba;
    status.pipeline_failed       = e->pipeline_failed;
    status.paused                = e->paused;
    status.stopped               = e->stopped;
    status.upload_pending        = e->has_pending_frame;
    status.loop_count            = e->loop_count;
    status.uploaded_sample_count = e->uploaded_sample_count;
    return status;
}

bool VideoTextureCache::ensureCpuStaging(Entry&) { return false; }
bool VideoTextureCache::startPipelineOnce(Entry&) { return false; }
bool VideoTextureCache::startPipeline(Entry&) { return false; }
bool VideoTextureCache::fallbackPipeline(Entry&, std::string_view) { return false; }
void VideoTextureCache::stopPipeline(Entry&) {}
bool VideoTextureCache::restartPipeline(Entry&) { return false; }
bool VideoTextureCache::loopPipeline(Entry&) { return false; }
bool VideoTextureCache::applyPipelinePlaybackState(Entry&) { return false; }
bool VideoTextureCache::setPaused(Entry&, bool) { return false; }
bool VideoTextureCache::stopPlayback(Entry&) { return false; }
bool VideoTextureCache::seekTo(Entry&, double) { return false; }
bool VideoTextureCache::uploadSample(Entry&, ::GstSample*) { return false; }
