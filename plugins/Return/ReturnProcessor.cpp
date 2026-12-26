#include "ReturnProcessor.h"

#include "AgentLauncher.h"
#include "ReturnEditor.h"

#include <algorithm>
#include <cmath>

ReturnProcessor::ReturnProcessor()
    : AudioProcessor(BusesProperties()
                         .withInput("Input", juce::AudioChannelSet::stereo(), true)
                         .withOutput("Output", juce::AudioChannelSet::stereo(), true))
{
    // The plug-in is transparent: whatever the host sends continues to the main
    // output untouched, and a copy goes to the virtual pair.
    setLatencySamples(0);
    openRings();
    startTimer(200);
}

ReturnProcessor::~ReturnProcessor()
{
    stopTimer();
    releaseResources();
}

wng::ControlBlock* ReturnProcessor::control() const noexcept
{
    return ringsOpen() ? mapping.block() : nullptr;
}

bool ReturnProcessor::openRings()
{
    // Publish all mappings once. A timer retry only opens missing objects,
    // never unmaps memory in use by processBlock.
    if (ringsOpen()) return true;
    if (! mapping.open()) return false;
    if (! returnRing.isOpen() && ! returnRing.open(wng::returnRingName())
        && ! returnRing.create(wng::returnRingName(), wng::kDefaultRate))
        return false;
    ready.store(true, std::memory_order_release);
    return true;
}

void ReturnProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    const juce::ScopedLock lock(stateLock);
    releaseResources();
    hostRate_.store(static_cast<uint32_t>(std::llround(sampleRate > 0 ? sampleRate : 48000.0)));
    const auto frames = static_cast<size_t>(juce::jmax(samplesPerBlock, 2048));
    scratch.assign(frames * 2, 0.0f);
    if (! wng::supportedRate(hostRate())) return;
    prepared.store(true, std::memory_order_release);
    maintainEndpoint();
    wng::launchAgentIfNeeded();
}

void ReturnProcessor::releaseResources()
{
    const juce::ScopedLock lock(stateLock);
    prepared.store(false, std::memory_order_release);
    if (auto* c = control(); c && endpoint.owns(c->returnOwner))
    {
        c->returnHeartbeat.store(0, std::memory_order_release);
        c->returnSeq.fetch_add(1, std::memory_order_release);
        endpoint.release(c->returnOwner);
    }
}

bool ReturnProcessor::occupied() const noexcept
{
    const auto* c = control();
    return prepared.load() && c && ! endpoint.owns(c->returnOwner);
}

void ReturnProcessor::maintainEndpoint()
{
    if (! prepared.load() || ! openRings()) return;
    auto* c = control();
    const auto now = wng::nowNs();
    const bool resume = ! endpoint.owns(c->returnOwner)
                        || ! wng::liveBeat(c->returnHeartbeat.load(), now);
    if (! endpoint.claim(c->returnOwner, now)) return;
    if (resume) publish();
    c->returnHeartbeat.store(now, std::memory_order_release);
}

bool ReturnProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    return layouts.getMainInputChannelSet() == juce::AudioChannelSet::stereo()
           && layouts.getMainOutputChannelSet() == juce::AudioChannelSet::stereo();
}

void ReturnProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    // The mix must keep flowing to the main output; this plug-in only listens.
    const int numSamples = buffer.getNumSamples();

    if (numSamples <= 0 || buffer.getNumChannels() < 2)
        return;

    auto* c = control();
    if (! prepared.load() || ! c || ! endpoint.owns(c->returnOwner)
        || ! returnRing.active() || c->returnApplied.load() != c->returnSeq.load())
    {
        level.store(0.0f, std::memory_order_relaxed);
        return;
    }

    const auto* left = buffer.getReadPointer(0);
    const auto* right = buffer.getReadPointer(1);
    float peak = 0.0f;
    const int capacity = static_cast<int>(scratch.size() / 2);
    for (int offset = 0; offset < numSamples; offset += capacity)
    {
        const int n = std::min(numSamples - offset, capacity);
        for (int i = 0; i < n; ++i)
        {
            scratch[2 * i] = left[offset + i];
            scratch[2 * i + 1] = right[offset + i];
            peak = std::max(peak, std::max(std::abs(left[offset + i]), std::abs(right[offset + i])));
        }
        returnRing.write(scratch.data(), static_cast<uint32_t>(n));
    }
    level.store(peak, std::memory_order_relaxed);
    written.fetch_add(static_cast<uint64_t>(numSamples), std::memory_order_relaxed);
}

juce::AudioProcessorEditor* ReturnProcessor::createEditor()
{
    return new ReturnEditor(*this);
}

void ReturnProcessor::getStateInformation(juce::MemoryBlock& destData)
{
    juce::ValueTree state("WannengyaReturn");

    {
        const juce::ScopedLock lock(stateLock);
        state.setProperty("pair", savedPair, nullptr);
    }

    juce::MemoryOutputStream stream(destData, false);
    state.writeToStream(stream);
}

void ReturnProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    if (data == nullptr || sizeInBytes <= 0)
        return;

    const auto state = juce::ValueTree::readFromData(data, static_cast<size_t>(sizeInBytes));

    if (! state.isValid() || ! state.hasType("WannengyaReturn"))
        return;

    const int pair = static_cast<int>(state.getProperty("pair", wng::kDefaultReturnPair));
    selectPair(pair);
}

void ReturnProcessor::selectPair(int pairIndex)
{
    {
        const juce::ScopedLock lock(stateLock);
        savedPair = juce::jlimit(0, wng::kDevicePairs - 1, pairIndex);
    }

    publish();
}

int ReturnProcessor::selectedPair() const noexcept
{
    const juce::ScopedLock lock(stateLock);
    return savedPair;
}

void ReturnProcessor::publish()
{
    const juce::ScopedLock lock(stateLock);
    auto* c = control();
    if (! prepared.load() || ! c || ! endpoint.owns(c->returnOwner)) return;
    c->returnApplied.store(0);
    returnRing.beginSession();
    returnRing.setHostSampleRate(hostRate());
    returnRing.setSampleRate(hostRate());
    c->returnPair.store(savedPair);
    c->returnHostRate.store(hostRate());
    c->returnSeq.fetch_add(1, std::memory_order_release);
}

void ReturnProcessor::timerCallback()
{
    const juce::ScopedLock lock(stateLock);
    if (! prepared.load()) return;
    maintainEndpoint();
    if (agentAlive()) launchTicks = 0;
    else if (++launchTicks >= 10)
    {
        launchTicks = 0;
        wng::launchAgentIfNeeded();
    }
}

bool ReturnProcessor::agentAlive() const noexcept
{
    const auto* c = control();

    if (c == nullptr)
        return false;

    const uint64_t heartbeat = c->heartbeat.load(std::memory_order_acquire);

    if (heartbeat == 0)
        return false;

    return wng::nowNs() - heartbeat < 2'000'000'000ull;
}

wng::State ReturnProcessor::returnState() const noexcept
{
    const auto* c = control();
    return c != nullptr ? static_cast<wng::State>(c->returnState.load(std::memory_order_relaxed))
                        : wng::State::Stopped;
}

wng::Fault ReturnProcessor::returnFault() const noexcept
{
    const auto* c = control();
    return c != nullptr ? static_cast<wng::Fault>(c->returnFault.load(std::memory_order_relaxed))
                        : wng::Fault::None;
}

float ReturnProcessor::outputPeak() const noexcept
{
    return level.load(std::memory_order_relaxed);
}

uint32_t ReturnProcessor::sampleRate() const noexcept
{
    return hostRate();
}

#ifndef WNG_PREVIEW
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new ReturnProcessor();
}
#endif
