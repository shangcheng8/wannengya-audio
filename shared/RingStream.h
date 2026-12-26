#pragma once

#include "Config.h"
#include "DriftBridge.h"
#include "RingBuffer.h"

#include <algorithm>
#include <array>

namespace wng {

// Consumer-side state, owned by one audio callback. No allocation on a rate
// or route change. A new generation invalidates both queued and filter history.
class RingStream
{
public:
    void prepare(uint32_t outputRate)
    {
        bridge.reset(outputRate);
        bridge.setTarget(kTargetFrames);
        generation = 0;
        inputRate = 0;
    }

    void render(RingBuffer& ring, float* output, uint32_t frames) noexcept
    {
        const auto rate = ring.sampleRate();
        if (! ring.active() || ! supportedRate(rate))
        {
            if (inputRate != 0) bridge.flush();
            inputRate = 0;
            std::fill_n(output, frames * 2, 0.0f);
            return;
        }

        auto* h = ring.header();
        const auto session = h->generation.load(std::memory_order_acquire);
        if (session != generation || inputRate != rate)
        {
            const auto start = h->sessionStart.load(std::memory_order_relaxed);
            if (h->readFrames.load(std::memory_order_relaxed) < start)
                h->readFrames.store(start, std::memory_order_release);
            bridge.flush();
            bridge.setInputRate(rate);
            generation = session;
            inputRate = rate;
        }

        // A suspended host can leave seconds of queued audio. Re-prime at
        // the live edge instead of draining an obsolete programme at 600 ppm.
        if (ring.available() > std::max(8192u, 3 * bridge.inputFramesFor(frames)))
        {
            ring.discardPending();
            bridge.flush();
        }

        while (frames > 0)
        {
            const uint32_t block = std::min(frames, 4096u);
            // During priming, count real host periods. Borrowing from a
            // large burst here would start playback before a reserve exists.
            const auto allowance = bridge.primed() ? 64u : 0u;
            uint32_t left = std::min(ring.available(), bridge.inputFramesFor(block) + allowance);
            while (left > 0)
            {
                const auto n = ring.read(scratch.data(), std::min(left, 2048u));
                if (n == 0) break;
                bridge.push(scratch.data(), n);
                left -= n;
            }
            bridge.pull(output, block);
            output += block * 2;
            frames -= block;
        }
    }

    DriftBridge bridge;

private:
    std::array<float, 2048 * 2> scratch {};
    uint64_t generation = 0;
    uint32_t inputRate = 0;
};

} // namespace wng
