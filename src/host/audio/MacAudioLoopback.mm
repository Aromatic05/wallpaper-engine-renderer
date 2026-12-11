#import "MacAudioLoopback.hpp"

#import <CoreAudio/AudioHardware.h>
#import <CoreAudio/AudioHardwareTapping.h>
#import <CoreAudio/CATapDescription.h>
#import <Foundation/Foundation.h>

#include "utils/Logging.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace wallpaper::audio
{

struct MacAudioLoopback::Impl : std::enable_shared_from_this<MacAudioLoopback::Impl> {
    std::mutex             state_mutex;
    AudioObjectID          tap_id { kAudioObjectUnknown };
    AudioObjectID          aggregate_device_id { kAudioObjectUnknown };
    AudioDeviceIOProcID    io_proc_id { nullptr };
    uint32_t               sample_rate { 48000 };
    uint32_t               channels { 2 };
    bool                   is_non_interleaved { false };
    std::atomic<bool>      running { false };
    std::atomic<bool>      cancelled { false };
    std::atomic<bool>      init_started { false };
    SampleCallback         callback;
    std::vector<float>     scratch_interleaved;

    static OSStatus IoProc(AudioObjectID          inDevice,
                           const AudioTimeStamp*  inNow,
                           const AudioBufferList* inInputData,
                           const AudioTimeStamp*  inInputTime,
                           AudioBufferList*       outOutputData,
                           const AudioTimeStamp*  inOutputTime,
                           void*                  inClientData) {
        (void)inDevice;
        (void)inNow;
        (void)inInputTime;
        (void)outOutputData;
        (void)inOutputTime;

        auto* self = static_cast<Impl*>(inClientData);
        if (self == nullptr || ! self->running.load(std::memory_order_acquire) ||
            inInputData == nullptr || inInputData->mNumberBuffers == 0 || ! self->callback) {
            return noErr;
        }

        if (inInputData->mNumberBuffers == 1) {
            const AudioBuffer& buf = inInputData->mBuffers[0];
            if (buf.mData == nullptr || buf.mDataByteSize == 0 || buf.mNumberChannels == 0) {
                return noErr;
            }
            const uint32_t ch = buf.mNumberChannels;
            const uint32_t frames =
                buf.mDataByteSize / (static_cast<uint32_t>(sizeof(float)) * ch);
            if (frames > 0) {
                self->callback(
                    static_cast<const float*>(buf.mData), frames, ch, self->sample_rate);
            }
            return noErr;
        }

        // Non-interleaved multi-buffer stereo/mono float32 layout.
        const AudioBuffer& buf0 = inInputData->mBuffers[0];
        if (buf0.mData == nullptr || buf0.mDataByteSize == 0) return noErr;
        const uint32_t frames = buf0.mDataByteSize / static_cast<uint32_t>(sizeof(float));
        if (frames == 0) return noErr;

        const float* left = static_cast<const float*>(buf0.mData);
        const float* right =
            (inInputData->mNumberBuffers > 1 && inInputData->mBuffers[1].mData != nullptr &&
             inInputData->mBuffers[1].mDataByteSize >= buf0.mDataByteSize)
                ? static_cast<const float*>(inInputData->mBuffers[1].mData)
                : left;

        const uint32_t capped =
            std::min<uint32_t>(frames, static_cast<uint32_t>(self->scratch_interleaved.size() / 2));
        if (capped == 0) return noErr;

        float* dst = self->scratch_interleaved.data();
        for (uint32_t i = 0; i < capped; ++i) {
            dst[i * 2]     = left[i];
            dst[i * 2 + 1] = right[i];
        }
        self->callback(dst, capped, 2, self->sample_rate);
        return noErr;
    }

    bool Start(SampleCallback cb) {
        if (! cb) return false;
        bool expected = false;
        if (! init_started.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) {
            return true;
        }
        {
            std::lock_guard<std::mutex> lock { state_mutex };
            scratch_interleaved.resize(8192 * 2, 0.0f);
            callback = std::move(cb);
        }

        // AudioDeviceCreateIOProcID can block inside coreaudiod while macOS displays
        // the System Audio Recording TCC consent prompt. Run initialization on a
        // detached background thread so the render loop and session teardown never stall.
        auto self = shared_from_this();
        std::thread([self = std::move(self)]() { self->StartOnBackgroundThread(); }).detach();
        return true;
    }

    void StartOnBackgroundThread() {
        if (cancelled.load(std::memory_order_acquire)) return;

        if (@available(macOS 14.2, *)) {
            @autoreleasepool {
                CATapDescription* tapDesc =
                    [[CATapDescription alloc] initStereoGlobalTapButExcludeProcesses:@[]];
                if (tapDesc == nil) {
                    LOG_ERROR("MacAudioLoopback: failed to allocate CATapDescription");
                    return;
                }
                tapDesc.name         = @"wallpaper-engine-renderer-loopback";
                tapDesc.UUID         = [NSUUID UUID];
                tapDesc.muteBehavior = CATapUnmuted;
                tapDesc.privateTap   = YES;

                AudioObjectID createdTap = kAudioObjectUnknown;
                OSStatus      status     = AudioHardwareCreateProcessTap(tapDesc, &createdTap);
                if (status != noErr || createdTap == kAudioObjectUnknown) {
                    LOG_ERROR(
                        "MacAudioLoopback: AudioHardwareCreateProcessTap failed (OSStatus=%d); "
                        "check System Audio Recording permission",
                        static_cast<int>(status));
                    return;
                }
                if (cancelled.load(std::memory_order_acquire)) {
                    AudioHardwareDestroyProcessTap(createdTap);
                    return;
                }
                {
                    std::lock_guard<std::mutex> lock { state_mutex };
                    tap_id = createdTap;
                }

                // Query tap UID
                CFStringRef                tapUIDRef = nullptr;
                UInt32                     propSize  = sizeof(tapUIDRef);
                AudioObjectPropertyAddress uidAddr {
                    kAudioTapPropertyUID,
                    kAudioObjectPropertyScopeGlobal,
                    kAudioObjectPropertyElementMain,
                };
                status = AudioObjectGetPropertyData(createdTap, &uidAddr, 0, nullptr, &propSize, &tapUIDRef);
                if (status != noErr || tapUIDRef == nullptr) {
                    LOG_ERROR("MacAudioLoopback: failed to read kAudioTapPropertyUID (OSStatus=%d)",
                              static_cast<int>(status));
                    CleanupHandles();
                    return;
                }
                NSString* tapUID = CFBridgingRelease(tapUIDRef);

                // Query tap format (sample rate & channel count)
                AudioStreamBasicDescription tapFormat {};
                propSize = sizeof(tapFormat);
                AudioObjectPropertyAddress fmtAddr {
                    kAudioTapPropertyFormat,
                    kAudioObjectPropertyScopeGlobal,
                    kAudioObjectPropertyElementMain,
                };
                if (AudioObjectGetPropertyData(createdTap, &fmtAddr, 0, nullptr, &propSize, &tapFormat) ==
                        noErr &&
                    tapFormat.mSampleRate > 0.0) {
                    sample_rate = static_cast<uint32_t>(std::lround(tapFormat.mSampleRate));
                    channels    = tapFormat.mChannelsPerFrame > 0 ? tapFormat.mChannelsPerFrame : 2;
                    is_non_interleaved =
                        (tapFormat.mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0;
                } else {
                    sample_rate        = 48000;
                    channels           = 2;
                    is_non_interleaved = false;
                }

                // Create private aggregate device wrapping the tap
                NSString* aggUID =
                    [NSString stringWithFormat:@"com.we-layerd.audio-tap.%@",
                                               [[NSUUID UUID] UUIDString]];
                NSDictionary* subTapDict = @{
                    @kAudioSubTapUIDKey : tapUID,
                    @kAudioSubTapDriftCompensationKey : @YES,
                };
                NSDictionary* aggDesc = @{
                    @kAudioAggregateDeviceNameKey : @"WE Layerd Audio Tap",
                    @kAudioAggregateDeviceUIDKey : aggUID,
                    @kAudioAggregateDeviceIsPrivateKey : @YES,
                    @kAudioAggregateDeviceIsStackedKey : @NO,
                    @kAudioAggregateDeviceTapAutoStartKey : @YES,
                    @kAudioAggregateDeviceTapListKey : @[ subTapDict ],
                };

                AudioObjectID createdAgg = kAudioObjectUnknown;
                status = AudioHardwareCreateAggregateDevice(
                    (__bridge CFDictionaryRef)aggDesc, &createdAgg);
                if (status != noErr || createdAgg == kAudioObjectUnknown) {
                    LOG_ERROR("MacAudioLoopback: AudioHardwareCreateAggregateDevice failed "
                              "(OSStatus=%d)",
                              static_cast<int>(status));
                    CleanupHandles();
                    return;
                }
                if (cancelled.load(std::memory_order_acquire)) {
                    AudioHardwareDestroyAggregateDevice(createdAgg);
                    CleanupHandles();
                    return;
                }
                {
                    std::lock_guard<std::mutex> lock { state_mutex };
                    aggregate_device_id = createdAgg;
                }

                AudioDeviceIOProcID createdProc = nullptr;
                status = AudioDeviceCreateIOProcID(
                    createdAgg, &Impl::IoProc, this, &createdProc);
                if (status != noErr || createdProc == nullptr) {
                    LOG_ERROR("MacAudioLoopback: AudioDeviceCreateIOProcID failed (OSStatus=%d)",
                              static_cast<int>(status));
                    CleanupHandles();
                    return;
                }
                if (cancelled.load(std::memory_order_acquire)) {
                    AudioDeviceDestroyIOProcID(createdAgg, createdProc);
                    CleanupHandles();
                    return;
                }
                {
                    std::lock_guard<std::mutex> lock { state_mutex };
                    io_proc_id = createdProc;
                }

                running.store(true, std::memory_order_release);
                status = AudioDeviceStart(createdAgg, createdProc);
                if (status != noErr) {
                    LOG_ERROR("MacAudioLoopback: AudioDeviceStart failed (OSStatus=%d)",
                              static_cast<int>(status));
                    running.store(false, std::memory_order_release);
                    CleanupHandles();
                    return;
                }
                if (cancelled.load(std::memory_order_acquire)) {
                    CleanupHandles();
                    return;
                }

                LOG_INFO("MacAudioLoopback: CoreAudio Process Tap started (sample_rate=%u, "
                         "channels=%u, non_interleaved=%d)",
                         sample_rate,
                         channels,
                         is_non_interleaved ? 1 : 0);
            }
        } else {
            LOG_INFO("MacAudioLoopback: CoreAudio Process Tap requires macOS 14.2 or newer");
        }
    }

    void CleanupHandles() {
        running.store(false, std::memory_order_release);
        AudioObjectID       agg  = kAudioObjectUnknown;
        AudioDeviceIOProcID proc = nullptr;
        AudioObjectID       tap  = kAudioObjectUnknown;
        {
            std::lock_guard<std::mutex> lock { state_mutex };
            agg                 = aggregate_device_id;
            proc                = io_proc_id;
            tap                 = tap_id;
            aggregate_device_id = kAudioObjectUnknown;
            io_proc_id          = nullptr;
            tap_id              = kAudioObjectUnknown;
        }
        if (agg != kAudioObjectUnknown && proc != nullptr) {
            AudioDeviceStop(agg, proc);
            AudioDeviceDestroyIOProcID(agg, proc);
        }
        if (agg != kAudioObjectUnknown) {
            AudioHardwareDestroyAggregateDevice(agg);
        }
        if (tap != kAudioObjectUnknown) {
            if (@available(macOS 14.2, *)) {
                AudioHardwareDestroyProcessTap(tap);
            }
        }
    }

    void Stop() {
        cancelled.store(true, std::memory_order_release);
        CleanupHandles();
    }

    ~Impl() { CleanupHandles(); }
};

MacAudioLoopback::MacAudioLoopback(): m_impl(std::make_shared<Impl>()) {}
MacAudioLoopback::~MacAudioLoopback() { Stop(); }

bool MacAudioLoopback::Start(SampleCallback callback) {
    return m_impl->Start(std::move(callback));
}

void MacAudioLoopback::Stop() { m_impl->Stop(); }

} // namespace wallpaper::audio
