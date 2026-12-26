#pragma once

#include <JuceHeader.h>

#include "Config.h"
#include "Control.h"

#include "RingBuffer.h"

#include <atomic>

// wannengya Return — writes the host's Main/Stream bus into a virtual output
// pair. The Agent plays that ring into the device, so OBS / 抖音 / 微信 see the
// finished mix as a microphone.
class ReturnProcessor final : public juce::AudioProcessor,
                              private juce::Timer
{
public:
    ReturnProcessor();
    ~ReturnProcessor() override;

    void prepareToPlay(double sampleRate, int samplesPerBlock) override;
    void releaseResources() override;
    bool isBusesLayoutSupported(const BusesLayout& layouts) const override;
    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return "wannengya Return"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return {}; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& destData) override;
    void setStateInformation(const void* data, int sizeInBytes) override;

    void selectPair(int pairIndex);
    int selectedPair() const noexcept;

    bool agentAlive() const noexcept;
    wng::State returnState() const noexcept;
    wng::Fault returnFault() const noexcept;
    float outputPeak() const noexcept;
    uint32_t sampleRate() const noexcept;

    uint32_t hostRate() const noexcept { return hostRate_.load(std::memory_order_relaxed); }
    bool ringsOpen() const noexcept { return ready.load(std::memory_order_acquire); }
    bool occupied() const noexcept;

private:
    void timerCallback() override;
    bool openRings();
    void maintainEndpoint();
    void publish();
    wng::ControlBlock* control() const noexcept;

    wng::ControlMapping mapping;
    wng::RingBuffer returnRing;

    std::vector<float> scratch;
    std::atomic<float> level { 0.0f };
    std::atomic<uint64_t> written { 0 };

    std::atomic<uint32_t> hostRate_ { wng::kDefaultRate };
    std::atomic<bool> ready { false };
    std::atomic<bool> prepared { false };
    wng::Endpoint endpoint;

    juce::CriticalSection stateLock;
    int savedPair = wng::kDefaultReturnPair;
    int launchTicks = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ReturnProcessor)
};
