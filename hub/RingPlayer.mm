#include "RingPlayer.h"

#include "AudioDevices.h"
#include "Config.h"
#include "RingStream.h"

#import <CoreAudio/CoreAudio.h>
#import <Foundation/Foundation.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <vector>

struct RingPlayer::Impl
{
    wng::RingBuffer* ring = nullptr;
    wng::RingStream stream;
    AudioDeviceID device = kAudioObjectUnknown;
    AudioDeviceIOProcID ioProc = nullptr;
    AudioStreamBasicDescription format {};
    std::string uid;
    std::atomic<uint64_t> lastCallback { 0 };
    std::atomic<bool> running { false };
    std::atomic<uint64_t> framesPlayed { 0 };
    std::vector<float> scratch;

    void handleOutput(AudioBufferList* output) noexcept
    {
        if (output == nullptr || output->mNumberBuffers == 0
            || ! running.load(std::memory_order_relaxed))
        {
            return;
        }

        const bool nonInterleaved = (format.mFormatFlags & kAudioFormatFlagIsNonInterleaved) != 0;
        const uint32_t channels = std::max<uint32_t>(1, format.mChannelsPerFrame);

        uint32_t frames = 0;

        if (nonInterleaved)
            frames = output->mBuffers[0].mDataByteSize / static_cast<uint32_t>(sizeof(float));
        else
            frames = output->mBuffers[0].mDataByteSize
                     / static_cast<uint32_t>(sizeof(float) * channels);

        if (frames == 0)
            return;

        for (UInt32 i = 0; i < output->mNumberBuffers; ++i)
            if (output->mBuffers[i].mData != nullptr)
                std::memset(output->mBuffers[i].mData, 0, output->mBuffers[i].mDataByteSize);

        if (static_cast<size_t>(frames) * 2 > scratch.size())
            return;

        if (output->mBuffers[0].mData == nullptr) return;
        if (nonInterleaved && output->mNumberBuffers > 1
            && output->mBuffers[1].mDataByteSize < frames * sizeof(float)) return;
        stream.render(*ring, scratch.data(), frames);

        if (nonInterleaved)
        {
            auto* left = static_cast<float*>(output->mBuffers[0].mData);
            float* right = output->mNumberBuffers > 1
                               ? static_cast<float*>(output->mBuffers[1].mData)
                               : nullptr;

            for (uint32_t i = 0; i < frames; ++i)
            {
                left[i] = scratch[static_cast<size_t>(i) * 2];
                if (right != nullptr)
                    right[i] = scratch[static_cast<size_t>(i) * 2 + 1];
            }
        }
        else
        {
            auto* destination = static_cast<float*>(output->mBuffers[0].mData);

            if (channels == 2)
            {
                std::memcpy(destination, scratch.data(),
                            static_cast<size_t>(frames) * 2 * sizeof(float));
            }
            else
            {
                for (uint32_t i = 0; i < frames; ++i)
                {
                    destination[static_cast<size_t>(i) * channels] = scratch[static_cast<size_t>(i) * 2];
                    destination[static_cast<size_t>(i) * channels + 1] = scratch[static_cast<size_t>(i) * 2 + 1];
                }
            }
        }

        lastCallback.store(wng::nowNs(), std::memory_order_relaxed);
        framesPlayed.fetch_add(frames, std::memory_order_relaxed);
    }
};

RingPlayer::RingPlayer() : impl(std::make_unique<Impl>()) {}

RingPlayer::~RingPlayer() { stop(); }

bool RingPlayer::start(const std::string& deviceUID, wng::RingBuffer& ring, std::string& error)
{
    stop();
    error.clear();

    AudioDeviceInfo info;
    if (! findDeviceByUID(deviceUID, info) || info.outputChannels < 2)
    {
        error = "Virtual output not found: " + deviceUID;
        return false;
    }

    if (! deviceHasStereoFloat(info.deviceID, true))
    {
        error = "The virtual output does not expose stereo float32";
        return false;
    }

    const uint32_t desiredRate = ring.sampleRate();

    if (wng::supportedRate(desiredRate))
        setDeviceSampleRate(info.deviceID, desiredRate);

    impl->ring = &ring;
    impl->uid = deviceUID;
    impl->device = info.deviceID;

    AudioObjectPropertyAddress formatAddress {
        kAudioDevicePropertyStreamFormat,
        kAudioObjectPropertyScopeOutput,
        kAudioObjectPropertyElementMain
    };

    UInt32 formatSize = sizeof(impl->format);

    if (AudioObjectGetPropertyData(impl->device, &formatAddress, 0, nullptr,
                                   &formatSize, &impl->format) != noErr)
    {
        error = "Could not read the virtual output format";
        return false;
    }

    const uint32_t deviceRate = static_cast<uint32_t>(std::llround(impl->format.mSampleRate));

    // A device locked to the other supported rate is still usable.
    // The stream resamples from the DAW's ring to the actual output clock.
    if (! wng::supportedRate(deviceRate) || impl->format.mChannelsPerFrame < 2)
    {
        error = "Virtual output must be stereo at 44100 or 48000 Hz";
        return false;
    }

    impl->stream.prepare(deviceRate);

    impl->scratch.assign(16384 * 2, 0.0f);
    ring.discardPending();
    ring.setActive(true);

    Impl* pointer = impl.get();
    OSStatus status = AudioDeviceCreateIOProcIDWithBlock(
        &impl->ioProc, impl->device, nullptr,
        ^(const AudioTimeStamp*, const AudioBufferList*, const AudioTimeStamp*,
          AudioBufferList* output, const AudioTimeStamp*)
        {
            pointer->handleOutput(output);
        });

    if (status != noErr)
    {
        error = "AudioDeviceCreateIOProcIDWithBlock failed: " + std::to_string(status);
        stop();
        return false;
    }

    impl->lastCallback.store(wng::nowNs());
    impl->running.store(true, std::memory_order_release);
    status = AudioDeviceStart(impl->device, impl->ioProc);

    if (status != noErr)
    {
        impl->running.store(false, std::memory_order_release);
        error = "AudioDeviceStart failed: " + std::to_string(status);
        stop();
        return false;
    }

    return true;
}

void RingPlayer::stop()
{
    impl->running.store(false, std::memory_order_release);

    if (impl->device != kAudioObjectUnknown && impl->ioProc != nullptr)
    {
        AudioDeviceStop(impl->device, impl->ioProc);
        AudioDeviceDestroyIOProcID(impl->device, impl->ioProc);
        impl->ioProc = nullptr;
    }

    impl->device = kAudioObjectUnknown;
    impl->uid.clear();
    if (impl->ring) impl->ring->setActive(false);
    impl->ring = nullptr;
}

bool RingPlayer::isRunning() const noexcept
{
    return impl->running.load(std::memory_order_acquire);
}

double RingPlayer::sampleRate() const noexcept
{
    return impl->format.mSampleRate;
}

std::string RingPlayer::deviceUID() const noexcept
{
    return impl->uid;
}

void RingPlayer::setTarget(uint32_t frames)
{
    impl->stream.bridge.setTarget(frames);
}


bool RingPlayer::healthy() const noexcept
{
    const auto last = impl->lastCallback.load(std::memory_order_relaxed);
    return isRunning() && wng::nowNs() - last < 3'000'000'000ull
           && std::abs(deviceSampleRate(impl->device) - sampleRate()) < 0.5;
}
