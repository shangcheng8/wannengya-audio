#include "CaptureProcessor.h"

#include "SystemCompat.h"

#include "AgentLauncher.h"
#include "CaptureEditor.h"
#include "ProcessList.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr int kControlTimerMs = 200;
constexpr int kLaunchIntervalTicks = 10;   // 2 s at 200 ms

wng::CaptureMode modeFor(bool app, bool channel)
{
    if (app && channel) return wng::CaptureMode::Both;
    if (app) return wng::CaptureMode::App;
    if (channel) return wng::CaptureMode::Channel;
    return wng::CaptureMode::Off;
}

} // namespace

CaptureProcessor::CaptureProcessor()
    : AudioProcessor(BusesProperties()
                         .withInput("Input", juce::AudioChannelSet::stereo(), true)
                         .withOutput("Output", juce::AudioChannelSet::stereo(), true))
{
    setLatencySamples(0);
    openRings();
    startTimer(kControlTimerMs);
}

CaptureProcessor::~CaptureProcessor()
{
    stopTimer();
    releaseResources();
}

wng::ControlBlock* CaptureProcessor::control() const noexcept
{
    return ringsOpen() ? mapping.block() : nullptr;
}

bool CaptureProcessor::openRings()
{
    // Publish all mappings once. A timer retry only opens missing objects,
    // never unmaps memory in use by processBlock.
    if (ringsOpen()) return true;
    if (! mapping.open()) return false;
    if (! tapRing.isOpen() && ! tapRing.open(wng::tapRingName())
        && ! tapRing.create(wng::tapRingName(), wng::kDefaultRate))
        return false;
    if (! channelRing.isOpen() && ! channelRing.open(wng::channelRingName())
        && ! channelRing.create(wng::channelRingName(), wng::kDefaultRate))
        return false;
    ready.store(true, std::memory_order_release);
    return true;
}

void CaptureProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    const juce::ScopedLock lock(stateLock);
    releaseResources();
    hostRate_.store(static_cast<uint32_t>(std::llround(sampleRate > 0 ? sampleRate : 48000.0)));
    const auto frames = static_cast<size_t>(juce::jmax(samplesPerBlock, 2048));
    tapScratch.assign(frames * 2, 0.0f);
    channelScratch.assign(frames * 2, 0.0f);
    tapStream.prepare(hostRate());
    channelStream.prepare(hostRate());
    if (! wng::supportedRate(hostRate())) return;
    prepared.store(true, std::memory_order_release);
    maintainEndpoint();
    wng::launchAgentIfNeeded();
}

void CaptureProcessor::releaseResources()
{
    const juce::ScopedLock lock(stateLock);
    prepared.store(false, std::memory_order_release);
    if (auto* c = control(); c && endpoint.owns(c->captureOwner))
    {
        c->mode.store(0, std::memory_order_relaxed);
        c->appPID.store(-1, std::memory_order_relaxed);
        c->captureHeartbeat.store(0, std::memory_order_release);
        c->captureSeq.fetch_add(1, std::memory_order_release);
        endpoint.release(c->captureOwner);
    }
}

bool CaptureProcessor::occupied() const noexcept
{
    const auto* c = control();
    return prepared.load() && c && ! endpoint.owns(c->captureOwner);
}

void CaptureProcessor::maintainEndpoint()
{
    if (! prepared.load() || ! openRings()) return;
    auto* c = control();
    const auto now = wng::nowNs();
    const bool resume = ! endpoint.owns(c->captureOwner)
                        || ! wng::liveBeat(c->captureHeartbeat.load(), now);
    if (! endpoint.claim(c->captureOwner, now)) return;
    if (resume) publish();
    c->captureHeartbeat.store(now, std::memory_order_release);
}

bool CaptureProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    const auto input = layouts.getMainInputChannelSet();
    const auto output = layouts.getMainOutputChannelSet();

    return (output == juce::AudioChannelSet::mono() || output == juce::AudioChannelSet::stereo())
           && (input == juce::AudioChannelSet::mono() || input == juce::AudioChannelSet::stereo());
}

//==================================================================================================
#pragma mark Audio
//==================================================================================================

void CaptureProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    const int numSamples = buffer.getNumSamples();

    if (numSamples <= 0)
        return;

    // This insert replaces the track input entirely: the room microphone on the
    // same bus must not leak into the recording.
    buffer.clear();

    auto* c = control();

    if (! prepared.load(std::memory_order_acquire) || ! c || ! endpoint.owns(c->captureOwner)
        || c->captureApplied.load() != c->captureSeq.load() || buffer.getNumChannels() == 0)
    {
        outputPeakValue.store(0.0f, std::memory_order_relaxed);
        return;
    }

    const auto rawMode = c->mode.load(std::memory_order_relaxed);
    const bool wantApp = rawMode == static_cast<uint32_t>(wng::CaptureMode::App)
                         || rawMode == static_cast<uint32_t>(wng::CaptureMode::Both);
    const bool wantChannel = rawMode == static_cast<uint32_t>(wng::CaptureMode::Channel)
                             || rawMode == static_cast<uint32_t>(wng::CaptureMode::Both);

    auto* left = buffer.getWritePointer(0);
    auto* right = buffer.getNumChannels() > 1 ? buffer.getWritePointer(1) : nullptr;

    float peak = 0.0f;

    const int capacity = static_cast<int>(tapScratch.size() / 2);
    for (int offset = 0; offset < numSamples; offset += capacity)
    {
        const auto n = std::min(numSamples - offset, capacity);
        if (wantApp) tapStream.render(tapRing, tapScratch.data(), n);
        if (wantChannel) channelStream.render(channelRing, channelScratch.data(), n);
        for (int i = 0; i < n; ++i)
        {
            const auto pos = static_cast<size_t>(i) * 2;
            const float l = (wantApp ? tapScratch[pos] : 0.f) + (wantChannel ? channelScratch[pos] : 0.f);
            const float r = (wantApp ? tapScratch[pos + 1] : 0.f) + (wantChannel ? channelScratch[pos + 1] : 0.f);
            left[offset + i] = right ? l : (l + r) * 0.5f;
            if (right) right[offset + i] = r;
            peak = std::max(peak, std::max(std::abs(l), std::abs(r)));
        }
    }

    outputPeakValue.store(peak, std::memory_order_relaxed);
    processedFrames.fetch_add(static_cast<uint64_t>(numSamples), std::memory_order_relaxed);
}

void CaptureProcessor::processBlockBypassed(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    // Keep the capture flowing even when the host natively bypasses the insert.
    processBlock(buffer, midi);
}

juce::AudioProcessorEditor* CaptureProcessor::createEditor()
{
    return new CaptureEditor(*this);
}

//==================================================================================================
#pragma mark State
//==================================================================================================

void CaptureProcessor::getStateInformation(juce::MemoryBlock& destData)
{
    // Deliberately avoid juce::ValueTree/var here. A ValueTree created inside
    // this plug-in used to abort in its destructor while the host was asking
    // for state during instantiation (the VST3 wrapper calls getState() right
    // after createInstance). Keep the state as plain little-endian primitives:
    // no ref-counted var, no cross-module juce::String destruction.
    constexpr juce::int32 stateMagic = 0x574E4743;   // 'WNGC'
    constexpr juce::int16 stateVersion = 2;

    juce::MemoryOutputStream stream (destData, false);
    stream.writeInt (stateMagic);
    stream.writeShort (stateVersion);

    {
        const juce::ScopedLock lock (stateLock);
        stream.writeString (savedBundleID);
        stream.writeString (savedName);
        stream.writeInt (savedPID);
        stream.writeInt (savedPair);
        stream.writeBool (savedUsePair);
    }
}

void CaptureProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    if (data == nullptr || sizeInBytes <= 0)
        return;

    juce::MemoryInputStream stream (data, static_cast<size_t> (sizeInBytes), false);

    // Version 1 states were ValueTree blobs written by older builds. There is
    // no safe way to parse those through var without risking the same abort,
    // so ignore them and start with the default selection instead.
    if (stream.readInt() != 0x574E4743)
        return;

    const auto version = stream.readShort();

    if (version < 2 || version > 2)
        return;

    const auto bundleID = stream.readString();
    const auto name = stream.readString();
    stream.readInt(); // A PID persisted by a previous session is never an identity.
    const auto pair = stream.readInt();
    const auto usePair = stream.readBool();

    if (stream.getNumBytesRemaining() < 0)
        return;

    const juce::ScopedLock lock (stateLock);
    savedBundleID = bundleID;
    savedName = name;
    savedPID = -1;
    selectedObject = 0;
    savedPair = juce::jlimit (0, wng::kDevicePairs - 1, pair);
    savedUsePair = usePair;
    restorePending = bundleID.isNotEmpty();
    lastRestoreMs = 0;
    publish();
}

//==================================================================================================
#pragma mark Selection
//==================================================================================================

void CaptureProcessor::selectApp(int32_t pid, const juce::String& bundleID, const juce::String& name)
{
    // A project saved on 14.2+ may still name an App when it is opened on macOS
    // 12 or 13. Remember the choice, but never ask the Agent for a tap there.
    const bool supported = wng::systemSupportsAppCapture();

    if (! supported)
        pid = -1;

    {
        const juce::ScopedLock lock(stateLock);
        savedPID = pid;
        selectedObject = pid > 0 ? processObjectForPID(pid) : 0;
        savedBundleID = supported ? bundleID : juce::String();
        savedName = supported ? name : juce::String();
        restorePending = false;
    }

    publish();
}

void CaptureProcessor::clearApp()
{
    selectApp(-1, {}, {});
}

void CaptureProcessor::setUsePair(bool use)
{
    {
        const juce::ScopedLock lock(stateLock);
        savedUsePair = use;
    }

    publish();
}

void CaptureProcessor::selectPair(int pairIndex)
{
    {
        const juce::ScopedLock lock(stateLock);
        savedPair = juce::jlimit(0, wng::kDevicePairs - 1, pairIndex);
        savedUsePair = true;
    }

    publish();
}

void CaptureProcessor::publish()
{
    const juce::ScopedLock lock(stateLock);
    auto* c = control();
    if (! prepared.load() || ! c || ! endpoint.owns(c->captureOwner)) return;

    const bool app = savedPID > 0 && ! restorePending && wng::systemSupportsAppCapture();
    c->captureApplied.store(0);
    c->appPID.store(app ? savedPID : -1);
    c->appObjectID.store(app ? selectedObject : 0);
    c->capturePair.store(savedPair);
    c->hostRate.store(hostRate());
    c->appBundleID.set(savedBundleID.toStdString());
    c->appName.set(savedName.toStdString());
    c->mode.store(static_cast<uint32_t>(modeFor(app, savedUsePair)));
    tapRing.setHostSampleRate(hostRate());
    channelRing.setHostSampleRate(hostRate());
    c->captureSeq.fetch_add(1, std::memory_order_release);
}

void CaptureProcessor::restore()
{
    if (! wng::systemSupportsAppCapture() || savedBundleID.isEmpty()) return;
    if (! restorePending && tapFault() != wng::Fault::ProcessGone) return;

    const auto now = juce::Time::getMillisecondCounter();
    if (lastRestoreMs && now - lastRestoreMs < 1500) return;
    lastRestoreMs = now;
    const auto processes = listAudioProcesses();
    for (const auto& process : processes)
    {
        if (juce::String::fromUTF8(process.bundleID.c_str()) == savedBundleID)
        {
            // Active processes sort first. Never fall back to a reused PID.
            savedPID = process.pid;
            selectedObject = process.objectID;
            restorePending = false;
            publish();
            return;
        }
    }
    if (! restorePending)
    {
        savedPID = -1;
        selectedObject = 0;
        restorePending = true;
        publish();
    }
}

void CaptureProcessor::timerCallback()
{
    const juce::ScopedLock lock(stateLock);
    if (! prepared.load()) return;
    maintainEndpoint();
    if (ringsOpen() && ! occupied()) restore();
    if (agentAlive()) launchTicks = 0;
    else if (++launchTicks >= kLaunchIntervalTicks)
    {
        launchTicks = 0;
        wng::launchAgentIfNeeded();
    }
}

bool CaptureProcessor::appSelected() const noexcept
{
    const juce::ScopedLock lock(stateLock);
    return savedPID > 0 || restorePending;
}

bool CaptureProcessor::pairSelected() const noexcept
{
    const juce::ScopedLock lock(stateLock);
    return savedUsePair;
}

int CaptureProcessor::selectedPair() const noexcept
{
    const juce::ScopedLock lock(stateLock);
    return savedPair;
}

juce::String CaptureProcessor::appName() const
{
    const juce::ScopedLock lock(stateLock);
    return savedName;
}

juce::String CaptureProcessor::appBundleID() const
{
    const juce::ScopedLock lock(stateLock);
    return savedBundleID;
}

int32_t CaptureProcessor::appPID() const noexcept
{
    const juce::ScopedLock lock(stateLock);
    return savedPID;
}

bool CaptureProcessor::agentAlive() const noexcept
{
    const auto* c = control();

    if (c == nullptr)
        return false;

    const uint64_t heartbeat = c->heartbeat.load(std::memory_order_acquire);

    if (heartbeat == 0)
        return false;

    return wng::nowNs() - heartbeat < 2'000'000'000ull;
}

wng::State CaptureProcessor::agentState() const noexcept
{
    const auto* c = control();
    return c != nullptr ? static_cast<wng::State>(c->state.load(std::memory_order_relaxed))
                        : wng::State::Stopped;
}

wng::Fault CaptureProcessor::agentFault() const noexcept
{
    const auto* c = control();
    return c != nullptr ? static_cast<wng::Fault>(c->fault.load(std::memory_order_relaxed))
                        : wng::Fault::None;
}

wng::State CaptureProcessor::tapState() const noexcept
{
    const auto* c = control();
    return c != nullptr ? static_cast<wng::State>(c->tapState.load(std::memory_order_relaxed))
                        : wng::State::Stopped;
}

wng::State CaptureProcessor::channelState() const noexcept
{
    const auto* c = control();
    return c != nullptr ? static_cast<wng::State>(c->channelState.load(std::memory_order_relaxed))
                        : wng::State::Stopped;
}

wng::Fault CaptureProcessor::tapFault() const noexcept
{
    const auto* c = control();
    return c != nullptr ? static_cast<wng::Fault>(c->tapFault.load(std::memory_order_relaxed))
                        : wng::Fault::None;
}

wng::Fault CaptureProcessor::channelFault() const noexcept
{
    const auto* c = control();
    return c != nullptr ? static_cast<wng::Fault>(c->channelFault.load(std::memory_order_relaxed))
                        : wng::Fault::None;
}

int CaptureProcessor::audioCapturePermissionRaw() const noexcept
{
    const auto* c = control();

    if (c == nullptr)
        return -1;

    const uint32_t raw = c->permissionRaw.load(std::memory_order_relaxed);
    return raw == 0xFFFFFFFFu ? -1 : static_cast<int>(raw);
}

int CaptureProcessor::microphonePermissionRaw() const noexcept
{
    const auto* c = control();

    if (c == nullptr)
        return -1;

    const uint32_t raw = c->microphoneRaw.load(std::memory_order_relaxed);
    return raw == 0xFFFFFFFFu ? -1 : static_cast<int>(raw);
}

float CaptureProcessor::tapPeak() const noexcept
{
    const auto* c = control();
    return c != nullptr ? c->tapPeak.load(std::memory_order_relaxed) : 0.0f;
}

float CaptureProcessor::channelPeak() const noexcept
{
    const auto* c = control();
    return c != nullptr ? c->channelPeak.load(std::memory_order_relaxed) : 0.0f;
}

float CaptureProcessor::outputPeak() const noexcept
{
    return outputPeakValue.load(std::memory_order_relaxed);
}

uint32_t CaptureProcessor::tapRate() const noexcept
{
    const auto* c = control();
    return c != nullptr ? c->tapRate.load(std::memory_order_relaxed) : 0u;
}

uint32_t CaptureProcessor::channelRate() const noexcept
{
    return ringsOpen() ? channelRing.sampleRate() : 0u;
}

float CaptureProcessor::tapGain() const noexcept
{
    const auto* c = control();
    return c != nullptr ? c->tapGain.load(std::memory_order_relaxed) : 1.0f;
}

int CaptureProcessor::driftPPM() const noexcept
{
    return static_cast<int>(std::lround(tapStream.bridge.appliedRatioPPM()));
}

uint64_t CaptureProcessor::underruns() const noexcept
{
    return tapStream.bridge.underruns() + channelStream.bridge.underruns();
}

#ifndef WNG_PREVIEW
juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new CaptureProcessor();
}
#endif
