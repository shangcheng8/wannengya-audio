#include "Control.h"
#include "RingStream.h"

#include <cmath>
#include <cstdio>
#include <vector>

using namespace wng;

static int failures = 0;
static void check(bool ok, const char* label)
{
    if (! ok) { std::fprintf(stderr, "FAIL: %s\n", label); ++failures; }
}

static void run(RingBuffer& producer, RingBuffer& reader, uint32_t in, uint32_t out,
                uint32_t frames, uint32_t offset, uint32_t burst = 0)
{
    producer.resetForProducer(in, "source");
    reader.discardPending();
    producer.setActive(true);
    RingStream stream;
    stream.prepare(out);
    std::vector<float> block(frames * 2);
    std::vector<float> input(2 * std::max(2 * frames, burst + 2 * frames), 0.25f);
    producer.write(input.data(), offset);
    unsigned bad = 0;
    uint64_t written = 0;
    for (uint64_t i = 1; i <= 1000; ++i)
    {
        uint64_t end = i * frames * in / out;
        if (burst) end = ((end + burst - 1) / burst) * burst;
        const auto n = static_cast<uint32_t>(end - written);
        written = end;
        if (producer.write(input.data(), n) != n) ++bad;
        stream.render(reader, block.data(), frames);
        if (i > 100)
            for (float sample : block)
                if (! std::isfinite(sample) || std::abs(sample - 0.25f) > 1e-4f) { ++bad; break; }
    }
    std::printf("%u -> %u frames=%u offset=%u burst=%u bad=%u queued=%u\n",
                in, out, frames, offset, burst, bad, reader.available());
    check(! bad && ! stream.bridge.overruns() && reader.available() <= burst + offset + 64,
          "steady audio after priming");
}

static double rms(double hz)
{
    SincResampler filter;
    filter.setStep(48000.0 / 44100);
    std::vector<float> input(2 * 48064), output(2 * 44100);
    for (size_t i = 0; i < input.size() / 2; ++i)
        input[2 * i] = input[2 * i + 1] = 0.5f * std::sin(2 * M_PI * hz * i / 48000);
    filter.push(input.data(), 48064);
    check(filter.process(output.data(), 44100) == 44100, "filter output length");
    double power = 0;
    for (auto x : output) power += x * x;
    return std::sqrt(power / output.size());
}

int main()
{
    const auto name = "/wng-test-" + std::to_string(getpid()) + "-" + std::to_string(arc4random());
    RingBuffer producer, reader;
    if (! producer.create(name, 48000)) { std::perror("test ring"); return 1; }
    const bool opened = reader.open(name);
    RingBuffer::unlink(name);
    if (! opened) return 1;

    for (auto in : {44100u, 48000u})
        for (auto out : {44100u, 48000u})
        {
            for (auto n : {64u, 128u, 256u, 512u, 1024u, 2048u, 4096u})
                run(producer, reader, in, out, n, 128);
            run(producer, reader, in, out, 128, 0, 512);
            run(producer, reader, in, out, 2048, 0);
            run(producer, reader, in, out, 128, 0, 2048);
        }

    RingStream stream;
    stream.prepare(48000);
    std::vector<float> old(48000 * 2, 0.25f), live(512, -0.25f), out(256);
    for (uint32_t rate : {48000u, 44100u, 48000u})
    {
        producer.setActive(false);
        producer.write(old.data(), 48000);
        producer.resetForProducer(rate, "new route");
        producer.setActive(true);
        for (int i = 0; i < 40; ++i)
        {
            const auto n = (i + 1) * 128 * rate / 48000 - i * 128 * rate / 48000;
            producer.write(live.data(), n);
            stream.render(reader, out.data(), 128);
            for (float x : out)
                if (x > 0.001f || (i > 5 && x > -0.24f)) { ++failures; break; }
        }
    }
    reader.discardPending();
    producer.write(old.data(), 48000);
    reader.discardPending();
    check(reader.available() == 0, "return discards backlog before start");

    const auto pass = rms(18000), stop = rms(23000);
    std::printf("48 -> 44.1 kHz: 18 kHz RMS %.6f, 23 kHz RMS %.6f\n", pass, stop);
    check(pass > 0.35 && pass < 0.36 && stop < 0.001, "anti-alias filter");

    Endpoint a, b;
    std::atomic<uint64_t> slot { 0 };
    check(a.claim(slot, 1) && ! b.claim(slot, 1), "exclusive owner");
    b.release(slot);
    check(a.owns(slot) && b.claim(slot, 6'000'000'001ull), "stale owner recovery");
    a.release(slot);
    check(b.owns(slot), "stale destructor cannot remove current owner");
    b.release(slot);
    check(a.claim(slot, 6'000'000'002ull), "immediate clean takeover");
    std::printf("stream failures: %d\n", failures);
    return failures ? 1 : 0;
}
