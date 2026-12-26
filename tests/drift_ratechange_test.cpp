// Checks the drift bridge across a host sample-rate change and verifies that
// calling setInputRate every block (as the Capture plug-in does) is harmless.
#include "DriftBridge.h"
#include <cmath>
#include <cstdio>
#include <vector>

using namespace wng;

static int failures = 0;
static void check(bool ok, const char* what)
{
    std::printf("  %s %s\n", ok ? "ok  " : "FAIL", what);
    if (! ok) ++failures;
}

int main()
{
    // 1) Set rate changes on the fly: 48000 -> 44100 with the same input rate.
    {
        DriftBridge b;
        b.reset(48000); b.setInputRate(48000); b.setTarget(128);
        std::vector<float> in(2048 * 2), out(1024 * 2);
        const uint32_t blk = 256;
        uint64_t produced = 0;
        for (int phase = 0; phase < 2; ++phase)
        {
            const uint32_t rate = phase == 0 ? 48000 : 44100;
            if (phase == 1) { b.reset(44100); b.setInputRate(44100); }
            int calls = (int)(rate * 5.0 / blk);
            uint64_t silent = 0;
            for (int c = 0; c < calls; ++c)
            {
                for (uint32_t i = 0; i < blk; ++i)
                {
                    const float v = 0.5f * std::sin(2 * M_PI * 997.0 * (produced + i) / rate);
                    in[i * 2] = v; in[i * 2 + 1] = v;
                }
                b.push(in.data(), blk); produced += blk;
                b.pull(out.data(), blk);
                if (c > 200)
                    for (uint32_t i = 0; i < blk; ++i) if (out[i * 2] == 0.0f) ++silent;
            }
            std::printf("phase %d rate %u: silence after prime=%llu\n", phase, rate,
                        (unsigned long long) silent);
            check(silent == 0, "no silence after the rate change settles");
        }
    }

    // 2) The Capture plug-in calls setInputRate on every audio block. That must
    //    not clear the controller's integrator (the old bug made the buffer
    //    level depend on the block size).
    {
        DriftBridge b;
        b.reset(44100); b.setInputRate(44100); b.setTarget(128);
        std::vector<float> in(1024 * 2, 0.25f), out(512 * 2);
        for (int c = 0; c < (int)(44100 * 10 / 512); ++c)
        {
            b.setInputRate(44100);
            b.push(in.data(), 512);
            b.pull(out.data(), 512);
        }
        std::printf("per-block setInputRate: buffered=%u ppm=%d\n", b.buffered(),
                    (int)b.appliedRatioPPM());
        check(b.buffered() < 300, "buffer stays near target with periodic setInputRate");
    }

    return failures == 0 ? 0 : 1;
}
