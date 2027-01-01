// SPDX-FileCopyrightText: 2026 Holtackers
// SPDX-License-Identifier: AGPL-3.0-only

#include "PluginProcessor.h"

#include "Oversampling.h"
#include "Parameters.h"
#include "PluginEditor.h"
#include "UnitPool.h"

#include <array>
#include <bit>
#include <cstdint>
JUCE_BEGIN_IGNORE_WARNINGS_GCC_LIKE("-Wshadow-field-in-constructor", "-Wzero-as-null-pointer-constant")
#include <pluginterfaces/vst/ivsteditcontroller.h>
JUCE_END_IGNORE_WARNINGS_GCC_LIKE

namespace
{
namespace params = eburklangopto::params;
namespace dsp = eburklangopto::dsp;
using FVO = juce::FloatVectorOperations;

int choiceIndex(const std::atomic<float>* param, int numChoices) noexcept
{
    return std::clamp(juce::roundToInt(param->load(std::memory_order_relaxed)), 0, numChoices - 1);
}

double value(const std::atomic<float>* param) noexcept
{
    return static_cast<double>(param->load(std::memory_order_relaxed));
}

/** dB to gain, with exactly 1 for 0 dB. A parameter's stored value goes through its normalised
    range in float, so Input Drive's default of 0 dB (range -12...+24) reads back as about 1e-7 dB;
    snapping it keeps the defaults free of a stray gain. */
double gainFromDb(double decibels) noexcept
{
    return std::abs(decibels) < 1.0e-4 ? 1.0 : dsp::dbToGain(decibels);
}

/** The next `count` values of a ramp. */
template <typename Value, typename Out>
void fillRamp(juce::SmoothedValue<Value>& ramp, Out* out, std::size_t count) noexcept
{
    if (ramp.isSmoothing())
        for (std::size_t i = 0; i < count; ++i)
            out[i] = static_cast<Out>(ramp.getNextValue());
    else
        std::fill(out, out + count, static_cast<Out>(ramp.getTargetValue()));
}

bool allFinite(const float* samples, int numSamples) noexcept
{
    // Without an early exit, so the compiler can check several samples at once.
    constexpr std::uint32_t exponent = 0x7f800000;
    std::uint32_t bad = 0;

    for (int i = 0; i < numSamples; ++i)
        bad |= (std::bit_cast<std::uint32_t>(samples[i]) & exponent) == exponent ? 1u : 0u;

    return bad == 0;
}

/** SC Low Cut choice to its corner in Hz (0 = off), in params::SidechainHpf order. */
constexpr std::array<double, 4> sidechainHighpassHz{0.0, 60.0, 90.0, 150.0};

static_assert(static_cast<int>(params::Timing::Fixed) == static_cast<int>(dsp::TimingMode::Fixed));
static_assert(static_cast<int>(params::Timing::Manual) ==
              static_cast<int>(dsp::TimingMode::Manual));
static_assert(static_cast<int>(params::Timing::FixedManual) ==
              static_cast<int>(dsp::TimingMode::FixedManual));
static_assert(static_cast<int>(params::Timing::FixedOpto) ==
              static_cast<int>(dsp::TimingMode::FixedOpto));
static_assert(static_cast<int>(params::StereoMode::Linked) ==
              static_cast<int>(dsp::StereoMode::Linked));
static_assert(static_cast<int>(params::StereoMode::DualMono) ==
              static_cast<int>(dsp::StereoMode::DualMono));
static_assert(static_cast<int>(params::StereoMode::MidSide) ==
              static_cast<int>(dsp::StereoMode::MidSide));
static_assert(static_cast<int>(params::StereoMode::Mono) == static_cast<int>(dsp::StereoMode::Mono));
static_assert(static_cast<int>(params::Oversampling::x8) + 1 ==
              EburklangOptoAudioProcessor::numPipelines);

/** The state's root attributes for the two units. Part of the session format: never change. */
constexpr std::array<const char*, 2> unitAttributes{"unitA", "unitB"};
} // namespace

EburklangOptoAudioProcessor::EburklangOptoAudioProcessor()
    : AudioProcessor(BusesProperties()
                         .withInput("Input", juce::AudioChannelSet::stereo(), true)
                         .withOutput("Output", juce::AudioChannelSet::stereo(), true)
                         .withInput("Sidechain", juce::AudioChannelSet::stereo(), false)),
      apvts(*this, nullptr, stateType, eburklangopto::params::createParameterLayout())
{
    inputDriveParam = apvts.getRawParameterValue(params::inputDrive);
    thresholdParam = apvts.getRawParameterValue(params::threshold);
    ratioParam = apvts.getRawParameterValue(params::ratio);
    attackParam = apvts.getRawParameterValue(params::attack);
    releaseParam = apvts.getRawParameterValue(params::release);
    timingParam = apvts.getRawParameterValue(params::timing);
    gainParam = apvts.getRawParameterValue(params::gain);
    mixParam = apvts.getRawParameterValue(params::mix);
    scHpfParam = apvts.getRawParameterValue(params::scHpf);
    scSourceParam = apvts.getRawParameterValue(params::scSource);
    stereoModeParam = apvts.getRawParameterValue(params::stereoMode);
    toleranceParam = apvts.getRawParameterValue(params::tolerance);
    heatParam = apvts.getRawParameterValue(params::heat);
    oversamplingParam = apvts.getRawParameterValue(params::oversampling);
    outputTrimParam = apvts.getRawParameterValue(params::outputTrim);
    levelMatchParam = apvts.getRawParameterValue(params::levelMatch);

    setUnits(UnitPool::get().draw());
    startTimerHz(ticksPerSecond);
}

EburklangOptoAudioProcessor::~EburklangOptoAudioProcessor()
{
    stopTimer();
    UnitPool::get().release(getUnits());
}

eburklangopto::dsp::UnitPair EburklangOptoAudioProcessor::getUnits() const noexcept
{
    const int packed = unitPair.load();
    return {packed & 0xff, packed >> 8};
}

void EburklangOptoAudioProcessor::setUnits(dsp::UnitPair pair) noexcept
{
    unitPair.store(pair.first | (pair.second << 8));
}

void EburklangOptoAudioProcessor::redrawUnits()
{
    setUnits(UnitPool::get().redraw(getUnits()));
    updateHostDisplay(juce::AudioProcessorListener::ChangeDetails{}.withNonParameterStateChanged(true));
}

const juce::String EburklangOptoAudioProcessor::getName() const
{
    return JucePlugin_Name;
}

int EburklangOptoAudioProcessor::effectivePipeline(double sampleRate, int choice) noexcept
{
    int index = std::clamp(choice, 0, numPipelines - 1);

    // The tolerance keeps 48 kHz x 8 = 384 kHz on the right side of the cap.
    while (index > 0 &&
           sampleRate * static_cast<double>(1 << index) > maxProcessingRate * (1.0 + 1.0e-9))
        --index;

    return index;
}

int EburklangOptoAudioProcessor::getActivePipeline() const noexcept
{
    const auto note = idleChange.load();
    return note != 0 && (note >> 8) == processCalls.load() ? static_cast<int>(note & 0xff) - 1
                                                           : activePipeline.load();
}

int EburklangOptoAudioProcessor::wantedPipeline() const noexcept
{
    return effectivePipeline(pipelineRate, choiceIndex(oversamplingParam, numPipelines));
}

bool EburklangOptoAudioProcessor::isOversamplingPending() const noexcept
{
    const double rate = preparedSampleRate.load();
    return rate > 0.0 &&
           effectivePipeline(rate, choiceIndex(oversamplingParam, numPipelines)) != getActivePipeline();
}

void EburklangOptoAudioProcessor::prepareToPlay(double sampleRate, int maximumBlockSize)
{
    int latency = 0;
    {
        const juce::SpinLock::ScopedLockType engine(engineLock);
        preparedSampleRate.store(0.0);
        pipelineRate = sampleRate;
        longestBlockSeconds.store(std::max(0, maximumBlockSize) / sampleRate);
        lastBlockPlaying.store(false);
        numChannels = std::clamp(getMainBusNumInputChannels(), 1, 2);

        // Every factor within the cap, so a later change needs no allocation.
        const int built = effectivePipeline(sampleRate, numPipelines - 1) + 1;
        int maxLatency = 0;

        for (int index = 0; index < numPipelines; ++index)
        {
            auto& p = pipelines[static_cast<std::size_t>(index)];

            if (index >= built)
            {
                p.built = false;
                continue;
            }

            p.built = true;
            p.factorLog2 = index;
            const auto taps = eburklangopto::makeOversamplingTaps(index);

            for (auto* oversampler : {&p.main, &p.key, &p.analysis})
                oversampler->prepare(taps, maxChunkSize);

            p.latency = p.main.getLatency();
            latencies[static_cast<std::size_t>(index)].store(p.latency);
            maxLatency = std::max(maxLatency, p.latency);
            const double rate = sampleRate * static_cast<double>(1 << index);
            p.control.prepare(rate);
            p.path.prepare(rate);
            p.levelMatcher.prepare(sampleRate);
        }

        jassert(maxLatency <= dsp::SlidingDelay::longest);
        current = wantedPipeline();
        latency = active().latency;
        handoff.next = -1;
        handoff.warm = std::max(1, juce::roundToInt(warmSeconds * sampleRate));
        handoff.fade = std::max(1, juce::roundToInt(fadeSeconds * sampleRate));
        handoff.slide = std::max(1, juce::roundToInt(slideSeconds * sampleRate));

        for (auto* delays : {&dryDelay, &bypassDelay})
            for (auto& delay : *delays)
                delay.prepare(maxLatency, maxChunkSize);

        for (auto* scratch :
             {&driven, &wet, &dry, &raw, &keyScratch, &other, &residualBuffer, &cleanBuffer})
            scratch->setSize(2, maxChunkSize);

        for (auto* ramp :
             {&makeupRamp, &heatRamp, &spreadRamp, &undriveRamp, &inputPeakRamp, &matchRamp,
              &gainRamp[0], &gainRamp[1]})
            ramp->resize(maxChunkSize);
        for (auto* ramp : {&driveRamp, &mixRamp, &trimRamp, &bypassRamp})
            ramp->resize(maxChunkSize);

        // The decode reads the matrix back by the active latency, whichever pipeline that is.
        stereo.prepare(sampleRate, maxLatency, maxChunkSize);
        bypassAmount.reset(sampleRate, rampSeconds);
        for (auto* ramp : {&driveGain, &makeupGain, &mix, &trimGain, &heat, &levelMatchAmount})
            ramp->reset(sampleRate, rampSeconds);
        unitSpread.reset(sampleRate, unitRampSeconds);

        for (auto* vu : {&inputVu, &outputVu})
            for (auto& channel : *vu)
                channel.prepare(sampleRate);

        resetState();
        idleChange.store(0);
        callsAtPrepare.store(processCalls.load());
    }

    // Outside the lock: the host may call back into the processor from this notification.
    tellLatency(latency);
    preparedSampleRate.store(sampleRate);
}

void EburklangOptoAudioProcessor::releaseResources()
{
    preparedSampleRate.store(0.0);
}

void EburklangOptoAudioProcessor::reset()
{
    // From any thread (CLAP hosts call it on the audio thread): the next block resets before it does
    // anything else, so nobody waits.
    resetPending.store(true);
    gainReductionDb.store(0.0f, std::memory_order_release);
    meters.clear();
}

void EburklangOptoAudioProcessor::resetState() noexcept
{
    // Nothing is left to hear, so a change under way is complete.
    if (handoff.active())
        current = handoff.next;

    handoff.next = -1;
    activePipeline.store(current);
    auto& pipeline = active();

    if (!pipeline.built)
        return;

    resetPending.store(false);
    units = getUnits();
    updateParameters();
    for (auto* ramp : {&driveGain, &makeupGain, &mix, &trimGain, &heat, &levelMatchAmount})
        ramp->setCurrentAndTargetValue(ramp->getTargetValue());
    unitSpread.setCurrentAndTargetValue(unitSpread.getTargetValue());
    firstBlock = true;
    for (auto* delays : {&dryDelay, &bypassDelay})
        for (auto& delay : *delays)
            delay.reset();
    stereo.reset();
    pipeline.levelMatcher.reset();
    pipeline.main.reset();
    pipeline.key.reset();
    pipeline.analysis.reset();
    pipeline.control.reset();
    pipeline.path.reset();
    pipeline.path.setAnalysis(analysing);

    scope.clear();
    grHistory.prepare(pipelineRate);
    gainReductionDb.store(0.0f, std::memory_order_release);
    for (auto* vu : {&inputVu, &outputVu})
        for (auto& channel : *vu)
            channel.reset();
    meters.clear();
}

void EburklangOptoAudioProcessor::takeOver(int target) noexcept
{
    // Timing and cell history don't depend on the rate, so a long release goes on where it was.
    const auto& from = active();
    auto& to = pipelines[static_cast<std::size_t>(target)];
    to.main.reset();
    to.key.reset();
    to.analysis.reset();
    to.path.reset();
    to.path.setAnalysis(analysing);
    to.control.reset();
    to.control.setSettings(from.control.getSettings());
    to.control.copyEnvelope(from.control);
    to.levelMatcher = from.levelMatcher;
}

void EburklangOptoAudioProcessor::startHandoff(int target) noexcept
{
    if (target == current || !pipelines[static_cast<std::size_t>(target)].built)
        return;

    takeOver(target);

    for (auto* slides : {&presentSlide, &nextSlide})
        for (auto& slide : *slides)
            slide.reset();

    handoff.next = target;
    handoff.position = 0;
    handoff.later = pipelines[static_cast<std::size_t>(target)].latency - active().latency;
}

void EburklangOptoAudioProcessor::changeAtOnce(int target) noexcept
{
    handoff.next = -1;

    if (target != current && pipelines[static_cast<std::size_t>(target)].built)
    {
        takeOver(target);
        current = target;
    }

    activePipeline.store(current);
}

int EburklangOptoAudioProcessor::pipelineTold() const noexcept
{
    for (std::size_t index = 0; index < pipelines.size(); ++index)
        if (pipelines[index].built && pipelines[index].latency == toldLatency.load())
            return static_cast<int>(index);

    return current;
}

void EburklangOptoAudioProcessor::advanceHandoff(int numSamples) noexcept
{
    if (!handoff.active())
        return;

    handoff.position += numSamples;

    if (handoff.position == handoff.warm)
    {
        auto& next = pipelines[static_cast<std::size_t>(handoff.next)];
        next.control.copyEnvelope(active().control);
        next.levelMatcher = active().levelMatcher;
    }
    else if (handoff.position == handoff.warm + handoff.fade)
        current = handoff.next;

    if (handoff.position >= handoff.end())
    {
        handoff.next = -1;
        activePipeline.store(current);
    }
}

bool EburklangOptoAudioProcessor::isBusesLayoutSupported(const BusesLayout& layouts) const
{
    const auto mainOut = layouts.getMainOutputChannelSet();

    if (mainOut != juce::AudioChannelSet::mono() && mainOut != juce::AudioChannelSet::stereo())
        return false;

    if (layouts.getMainInputChannelSet() != mainOut)
        return false;

    // Sidechain: off, mono or stereo (any of them with either main layout).
    if (layouts.inputBuses.size() > 1)
    {
        const auto sidechain = layouts.getChannelSet(true, 1);

        if (!sidechain.isDisabled() && sidechain != juce::AudioChannelSet::mono() &&
            sidechain != juce::AudioChannelSet::stereo())
            return false;
    }

    return true;
}

void EburklangOptoAudioProcessor::timerCallback()
{
    updateFromMessageThread();
}

int EburklangOptoAudioProcessor::idleTicksToCommit() const noexcept
{
    const double patience = lastBlockPlaying.load() ? 1.0 : 0.1;
    return static_cast<int>(std::ceil((patience + 2.0 * longestBlockSeconds.load()) * ticksPerSecond));
}

void EburklangOptoAudioProcessor::updateFromMessageThread()
{
    // A host that stopped calling process (stopped transport, FX idle) isn't processing audio, so the
    // next block may start on the new factor. It alone touches the pipelines; this leaves it a note.
    const auto calls = processCalls.load(std::memory_order_relaxed);
    const int ticksNeeded = idleTicksToCommit();
    idleTicks = calls == lastProcessCalls ? std::min(idleTicks + 1, ticksNeeded) : 0;
    lastProcessCalls = calls;

    if (idleTicks >= ticksNeeded && !isNonRealtime() && isOversamplingPending())
        idleChange.store(idleNote(calls, effectivePipeline(preparedSampleRate.load(),
                                                           choiceIndex(oversamplingParam, numPipelines))));

    // A host without a transport may process without end, so ask it for a restart, once per choice:
    // prepareToPlay() then switches. Until it does, delay and reported latency stay as they are.
    // JUCE's only way to ask is to announce a latency change; the CLAP wrapper sends request_restart.
    const bool pending = isOversamplingPending();
    const int choice = choiceIndex(oversamplingParam, numPipelines);

    if (!pending)
        restartRequestedFor = -1;
    else if (idleTicks == 0 && !hostHasTransport.load() && !isNonRealtime() &&
             restartRequestedFor != choice)
    {
        restartRequestedFor = choice;
        updateHostDisplay(ChangeDetails().withLatencyChanged(true));
    }

    // JUCE passes a changed latency on: VST3 kLatencyChanged, CLAP request_restart. Never during a
    // render: the host may restart the plugin for it, in the middle of the file.
    const int latency = latencies[static_cast<std::size_t>(getActivePipeline())].load();

    if (preparedSampleRate.load() > 0.0 && !isNonRealtime() && latency != getLatencySamples())
        tellLatency(latency);
}

void EburklangOptoAudioProcessor::tellLatency(int samples)
{
    toldLatency.store(samples);
    setLatencySamples(samples);
}

//==============================================================================
void EburklangOptoAudioProcessor::updateParameters() noexcept
{
    dsp::ControlSettings settings;
    settings.thresholdDbfs = dsp::dbuToDbfs(value(thresholdParam));
    settings.ratio = value(ratioParam);
    settings.attackSeconds = value(attackParam) * 1.0e-3;
    settings.releaseSeconds = value(releaseParam);
    settings.timing = static_cast<dsp::TimingMode>(choiceIndex(timingParam, 4));
    settings.sidechainHighpassHz =
        sidechainHighpassHz[static_cast<std::size_t>(choiceIndex(scHpfParam, 4))];
    const auto mode = static_cast<dsp::StereoMode>(choiceIndex(stereoModeParam, 4));
    settings.linked = dsp::isLinked(mode);
    stereo.setMode(mode);

    const auto wanted = getUnits();
    if (!(unitSpread.getCurrentValue() > 0.0))
        units = wanted;
    unitSpread.setTargetValue(units == wanted ? value(toleranceParam) / 100.0 : 0.0);

    for (int ch = 0; ch < 2; ++ch)
    {
        const auto unit = dsp::unitCharacter(units[static_cast<std::size_t>(ch)],
                                             unitSpread.getCurrentValue());
        forEachRunning([&](Pipeline& p)
                       { p.control.setTimeScales(ch, unit.attackTime, unit.releaseTime); });
    }

    forEachRunning([&](Pipeline& p) { p.control.setSettings(settings); });

    useExternalSidechain =
        choiceIndex(scSourceParam, 2) == static_cast<int>(params::SidechainSource::External);

    driveGain.setTargetValue(gainFromDb(value(inputDriveParam)));
    makeupGain.setTargetValue(gainFromDb(value(gainParam)));
    mix.setTargetValue(value(mixParam) / 100.0);
    trimGain.setTargetValue(gainFromDb(value(outputTrimParam)));
    heat.setTargetValue(value(heatParam) / 100.0);
    levelMatchAmount.setTargetValue(
        choiceIndex(levelMatchParam, 2) == static_cast<int>(params::LevelMatch::On) ? 1.0 : 0.0);
}

void EburklangOptoAudioProcessor::setAnalysis(bool on) noexcept
{
    if (on)
        scope.clear();

    forEachRunning(
        [on](Pipeline& p)
        {
            if (on)
                p.analysis.reset();
            p.path.setAnalysis(on);
        });
    analysing = on;
}

void EburklangOptoAudioProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    process(buffer, false);
}

void EburklangOptoAudioProcessor::processBlockBypassed(juce::AudioBuffer<float>& buffer,
                                                    juce::MidiBuffer&)
{
    process(buffer, true);
}

void EburklangOptoAudioProcessor::process(juce::AudioBuffer<float>& buffer, bool bypassed)
{
    juce::ScopedNoDenormals noDenormals;

    // Taken only by a prepareToPlay() that the host mustn't call meanwhile.
    const juce::SpinLock::ScopedTryLockType engine(engineLock);

    if (!engine.isLocked())
    {
        buffer.clear();
        return;
    }

    // A block without samples holds no audio. Some hosts send them to hand over parameters, also before
    // the project's state, which then must still find that nothing has been played.
    if (buffer.getNumSamples() == 0)
        return;

    // A note counts only if no block has come since it was written: then there really was a pause.
    const auto note = idleChange.load();

    if (active().built && note != 0 && (note >> 8) == processCalls.load(std::memory_order_relaxed))
        changeAtOnce(static_cast<int>(note & 0xff) - 1);

    processCalls.fetch_add(1);

    if (!active().built)
        return;

    // Before the first block there is nothing to glide from. Hosts prepare the plugin and then load the
    // project or set its controls, so start at the values of now, not at those of prepareToPlay().
    if (resetPending.load(std::memory_order_relaxed) || firstBlock)
        resetState();

    // A playing transport or an offline render is audio in flight: oversampling waits for it. So is
    // any block of a host without a transport, which never says that it has stopped.
    bool stopped = false;
    bool transportKnown = false;
    if (auto* playHead = getPlayHead())
        if (const auto position = playHead->getPosition())
        {
            transportKnown = true;
            stopped = !position->getIsPlaying() && !position->getIsRecording();
        }

    const bool running = !stopped || isNonRealtime();
    lastBlockPlaying.store(running);
    hostHasTransport.store(transportKnown);
    const double blockSeconds = buffer.getNumSamples() / pipelineRate;
    if (blockSeconds > longestBlockSeconds.load(std::memory_order_relaxed))
        longestBlockSeconds.store(blockSeconds);

    // A render keeps to the latency the host knows: no change goes on, and one that wasn't reported
    // yet is undone. The choice is carried out after the render.
    if (isNonRealtime() && (handoff.active() || pipelineTold() != current))
        changeAtOnce(pipelineTold());

    if (!running && !handoff.active())
    {
        if (firstBlock) // nothing in the filters yet that could be missed
            changeAtOnce(wantedPipeline());
        else
            startHandoff(wantedPipeline());
    }

    const float target = bypassed ? 1.0f : 0.0f;
    if (firstBlock)
    {
        bypassAmount.setCurrentAndTargetValue(target);
        firstBlock = false;
    }
    else
        bypassAmount.setTargetValue(target);

    // Clear the output channels that have no main input channel behind them.
    const int mainInputs = getMainBusNumInputChannels();
    const int outputs = getTotalNumOutputChannels();

    for (int channel = mainInputs; channel < outputs; ++channel)
        buffer.clear(channel, 0, buffer.getNumSamples());

    const int numMain = std::min({mainInputs, getMainBusNumOutputChannels(),
                                  buffer.getNumChannels(), numChannels});

    if (numMain <= 0)
        return;

    // The sidechain bus, when the host has it enabled.
    int numSidechain = 0;
    int sidechainFirst = 0;

    if (getBusCount(true) > 1 && getBus(true, 1)->isEnabled())
    {
        sidechainFirst = getChannelIndexInProcessBlockBuffer(true, 1, 0);
        numSidechain = std::min({getBus(true, 1)->getNumberOfChannels(),
                                 buffer.getNumChannels() - sidechainFirst, 2});
    }

    float maxGainReduction = 0.0f;

    for (int start = 0, numSamples = 0; start < buffer.getNumSamples(); start += numSamples)
    {
        numSamples = std::min(maxChunkSize, buffer.getNumSamples() - start);

        if (handoff.active())
            numSamples = std::min(numSamples, handoff.untilNextStage());

        std::array<float*, 2> main{};
        std::array<const float*, 2> sidechain{};

        for (int ch = 0; ch < numMain; ++ch)
            main[static_cast<std::size_t>(ch)] = buffer.getWritePointer(ch, start);

        for (int ch = 0; ch < numSidechain; ++ch)
            sidechain[static_cast<std::size_t>(ch)] =
                buffer.getReadPointer(sidechainFirst + ch, start);

        processChunk(main.data(), numMain, sidechain.data(), numSidechain, numSamples);
        advanceHandoff(numSamples);

        if (bypassed)
            continue;
        const auto& control = active().control;

        for (int ch = 0; ch < numMain; ++ch)
            maxGainReduction =
                std::max(maxGainReduction, static_cast<float>(control.getGainReductionDb(ch)));
    }

    gainReductionDb.store(maxGainReduction, std::memory_order_release);
    grHistory.publish();
    scope.publish();
    publishMeters(numMain);
}

void EburklangOptoAudioProcessor::publishMeters(int numMain) noexcept
{
    for (int ch = 0; ch < eburklangopto::dsp::VUMeterReadings::numChannels; ++ch)
    {
        // A mono bus shows its one channel on both sides.
        const auto source = static_cast<std::size_t>(std::min(ch, numMain - 1));
        const auto index = static_cast<std::size_t>(ch);
        inputVu[source].flushDenormals();
        outputVu[source].flushDenormals();
        meters.inputDbfs[index].store(static_cast<float>(inputVu[source].getLevelDbfs()),
                                      std::memory_order_release);
        meters.outputDbfs[index].store(static_cast<float>(outputVu[source].getLevelDbfs()),
                                       std::memory_order_release);
    }
}

void EburklangOptoAudioProcessor::processChunk(float* const* main, int numMain,
                                            const float* const* sidechain, int numSidechain,
                                            int numSamples) noexcept
{
    const auto n = static_cast<std::size_t>(numSamples);
    updateParameters();

    const bool analyse =
        drawerView.load(std::memory_order_relaxed) == static_cast<int>(DrawerView::Harmonics);

    if (analyse != analysing)
        setAnalysis(analyse);

    fillRamp(driveGain, undriveRamp.data(), n);

    for (std::size_t i = 0; i < n; ++i)
    {
        driveRamp[i] = static_cast<float>(undriveRamp[i]);
        undriveRamp[i] = 1.0 / undriveRamp[i];
    }

    unitsMoving = unitSpread.isSmoothing();
    fillRamp(makeupGain, makeupRamp.data(), n);
    fillRamp(heat, heatRamp.data(), n);
    fillRamp(unitSpread, spreadRamp.data(), n);
    fillRamp(mix, mixRamp.data(), n);
    fillRamp(trimGain, trimRamp.data(), n);
    matching = levelMatchAmount.isSmoothing() || levelMatchAmount.getTargetValue() > 0.0;
    bypassing = bypassAmount.isSmoothing() || bypassAmount.getTargetValue() > 0.0f;
    fillRamp(levelMatchAmount, matchRamp.data(), n);
    fillRamp(bypassAmount, bypassRamp.data(), n);

    // A non-finite input sample would stay in the delay lines and the oversamplers' and models'
    // filter states, so it becomes 0 before anything else sees it.
    for (int ch = 0; ch < numMain; ++ch)
        if (!allFinite(main[ch], numSamples))
            for (int i = 0; i < numSamples; ++i)
                if (!std::isfinite(main[ch][i]))
                    main[ch][i] = 0.0f;

    for (int ch = 0; ch < numMain; ++ch)
        inputVu[static_cast<std::size_t>(ch)].process(main[ch], numSamples);

    for (int i = 0; i < numSamples; ++i)
    {
        double magnitude = 0.0;

        for (int ch = 0; ch < numMain; ++ch)
            magnitude = std::max(magnitude, static_cast<double>(std::abs(main[ch][i])));

        inputPeakRamp[static_cast<std::size_t>(i)] = magnitude;
    }

    // The external key, oversampled alongside the main input (copied so it can be sanitised).
    const int numKey = useExternalSidechain ? numSidechain : 0;

    for (int ch = 0; ch < numKey; ++ch)
    {
        float* key = keyScratch.getWritePointer(ch);

        for (int i = 0; i < numSamples; ++i)
            key[i] = std::isfinite(sidechain[ch][i]) ? sidechain[ch][i] : 0.0f;
    }

    for (int ch = 0; ch < numMain; ++ch)
        bypassDelay[static_cast<std::size_t>(ch)].write(main[ch], numSamples);

    // Stereo Mode: from here to the decode below the channels are L/R, M/S or mono sum and side.
    // The external key goes through the same matrix, so in M/S the mid is keyed by the key's mid.
    const bool matrix = numMain == 2 && !stereo.isIdentity();

    if (matrix)
    {
        float* keyLeft = numKey == 2 ? keyScratch.getWritePointer(0) : nullptr;
        float* keyRight = numKey == 2 ? keyScratch.getWritePointer(1) : nullptr;

        for (int i = 0; i < numSamples; ++i)
        {
            stereo.encode(main[0][i], main[1][i]);

            if (keyLeft != nullptr)
                stereo.encodeKey(keyLeft[i], keyRight[i]);
        }
    }

    for (int ch = 0; ch < numMain; ++ch)
    {
        FVO::multiply(driven.getWritePointer(ch), main[ch], driveRamp.data(), numSamples);
        dryDelay[static_cast<std::size_t>(ch)].write(driven.getReadPointer(ch), numSamples);
    }

    // The input is taken; from here `main` is the output. The next pipeline goes first, so that the
    // meters, the history and the scope get the one that is heard.
    const bool both = handoff.active() && handoff.both();

    if (both)
        render(pipelines[static_cast<std::size_t>(handoff.next)], other.getArrayOfWritePointers(),
               numMain, numKey, numSamples, matrix);

    render(active(), main, numMain, numKey, numSamples, matrix);

    if (handoff.active())
    {
        // How far a slide has come, 0 to 1. It starts a moment late, when the delay's line is full,
        // and ends a moment early.
        const auto slid = [&](int begin, int i)
        {
            constexpr int margin = 8;
            return std::clamp(static_cast<double>(handoff.position + i - begin - margin) /
                                  std::max(1, handoff.slide - 2 * margin),
                              0.0, 1.0);
        };
        const int faded = handoff.warm + handoff.fade;

        for (int ch = 0; ch < numMain; ++ch)
        {
            auto& present = presentSlide[static_cast<std::size_t>(ch)];
            auto& next = nextSlide[static_cast<std::size_t>(ch)];
            const float* ahead = other.getReadPointer(ch);

            for (int i = 0; i < numSamples; ++i)
            {
                if (!both)
                {
                    main[ch][i] = next.process(main[ch][i], -handoff.later * (1.0 - slid(faded, i)));
                    continue;
                }

                const float a = present.process(main[ch][i], std::max(0, handoff.later) * slid(0, i));
                const float b = next.process(ahead[i], std::max(0, -handoff.later));
                const int into = handoff.position + i - handoff.warm;
                main[ch][i] = into <= 0 ? a
                                        : std::lerp(a, b, static_cast<float>(into) /
                                                              static_cast<float>(handoff.fade));
            }
        }
    }

    // The gain-reduction history: the heard pipeline's GR, the raw input's peak.
    const bool bypassed = bypassAmount.getTargetValue() > 0.5f;

    for (int i = 0; i < numSamples; ++i)
    {
        const auto j = static_cast<std::size_t>(i);
        grHistory.push(bypassed ? 1.0 : gainRamp[0][j],
                       bypassed ? 1.0 : gainRamp[numMain > 1 ? 1 : 0][j], inputPeakRamp[j]);
    }

    if (analyse)
        recordScope(numMain, numSamples, matrix);

    for (int ch = 0; ch < numMain; ++ch)
        outputVu[static_cast<std::size_t>(ch)].process(main[ch], numSamples);
}

void EburklangOptoAudioProcessor::recordScope(int numMain, int numSamples, bool matrix) noexcept
{
    // Taken before Mix, Output Trim and Level Match.
    const bool bypassed = bypassAmount.getTargetValue() > 0.5f;

    for (int ch = 0; ch < numMain; ++ch)
        FVO::subtract(cleanBuffer.getWritePointer(ch), wet.getReadPointer(ch),
                      residualBuffer.getReadPointer(ch), numSamples);

    if (matrix)
        for (auto* buffer : {&cleanBuffer, &residualBuffer})
        {
            float* a = buffer->getWritePointer(0);
            float* b = buffer->getWritePointer(1);

            for (int i = 0; i < numSamples; ++i)
                stereo.decode(a[i], b[i], numSamples - 1 - i + active().latency);
        }

    const float k = 1.0f / static_cast<float>(numMain);

    for (int i = 0; i < numSamples; ++i)
    {
        float clean = 0.0f, added = 0.0f;

        for (int ch = 0; ch < numMain; ++ch)
        {
            clean += (bypassed ? raw : cleanBuffer).getReadPointer(ch)[i];
            if (!bypassed)
                added += residualBuffer.getReadPointer(ch)[i];
        }

        scope.push(clean * k, added * k);
    }
}

void EburklangOptoAudioProcessor::render(Pipeline& pipeline, float* const* outputs, int numMain, int numKey,
                                         int numSamples, bool matrix) noexcept
{
    // A single raw, latency-matched reference for bypass and both power trackers.
    for (int ch = 0; ch < numMain; ++ch)
    {
        bypassDelay[static_cast<std::size_t>(ch)].read(raw.getWritePointer(ch), pipeline.latency);
        dryDelay[static_cast<std::size_t>(ch)].read(dry.getWritePointer(ch), pipeline.latency);
    }

    processPipeline(pipeline, numMain, numKey, numSamples);

    // Mix at the driven level, then trim and decode at the input sample's matrix.
    for (int ch = 0; ch < numMain; ++ch)
    {
        float* out = outputs[ch];
        FVO::subtract(out, wet.getReadPointer(ch), dry.getReadPointer(ch), numSamples);
        FVO::multiply(out, mixRamp.data(), numSamples);
        FVO::add(out, dry.getReadPointer(ch), numSamples);
        FVO::multiply(out, trimRamp.data(), numSamples);
    }

    if (matrix)
        for (int i = 0; i < numSamples; ++i)
            stereo.decode(outputs[0][i], outputs[1][i], numSamples - 1 - i + pipeline.latency);

    // Never hand non-finite samples to the host (last line of defence).
    for (int ch = 0; ch < numMain; ++ch)
        if (!allFinite(outputs[ch], numSamples))
            for (int c = 0; c < numMain; ++c)
                FVO::clear(outputs[c], numSamples);

    // Keep tracking even through bypass. Only the final output follows bypassRamp.
    for (int i = 0; i < numSamples; ++i)
    {
        double inPower = 0.0, outPower = 0.0;
        for (int ch = 0; ch < numMain; ++ch)
        {
            const double in = raw.getSample(ch, i), out = outputs[ch][i];
            inPower += in * in;
            outPower += out * out;
        }

        pipeline.levelMatcher.follow(inPower / numMain, outPower / numMain);

        // With both off the output is already in place.
        if (!matching && !bypassing)
            continue;

        const auto j = static_cast<std::size_t>(i);
        const double gain = pipeline.levelMatcher.getGain();
        const auto factor = static_cast<float>(1.0 + matchRamp[j] * (gain - 1.0));

        for (int ch = 0; ch < numMain; ++ch)
        {
            const float processed = outputs[ch][i] * factor;
            const float output = std::lerp(processed, raw.getSample(ch, i), bypassRamp[j]);
            outputs[ch][i] = std::isfinite(output) ? output : 0.0f;
        }
    }

    pipeline.levelMatcher.flushDenormals();
}

void EburklangOptoAudioProcessor::processPipeline(Pipeline& pipeline, int numMain, int numKey,
                                                  int numSamples) noexcept
{
    const int factor = 1 << pipeline.factorLog2;
    const bool external = numKey > 0;
    const int numDetectors = external ? numKey : numMain;

    for (int ch = 0; ch < numMain; ++ch)
        pipeline.main.up(ch, driven.getReadPointer(ch), numSamples);

    for (int ch = 0; ch < numKey; ++ch)
        pipeline.key.up(ch, keyScratch.getReadPointer(ch), numSamples);

    // A missing second channel runs as a copy of the first and is dropped.
    const auto second = [](int channels) { return channels > 1 ? 1 : 0; };
    float* left = pipeline.main.samples(0);
    float* right = pipeline.main.samples(second(numMain));
    const float* keyLeft = pipeline.key.samples(0);
    const float* keyRight = pipeline.key.samples(second(numKey));
    // The residual is written at the processing rate into its own down-sampler's buffer.
    float* residualLeft = pipeline.analysis.samples(0);
    float* residualRight = pipeline.analysis.samples(second(numMain));

    // One stage at a time over a few base-rate samples, both channels together. Gain, Heat,
    // Tolerance and Drive's compensation hold for one base-rate sample.
    constexpr int maxBase = 32;
    alignas(dsp::Pair) std::array<dsp::Pair, static_cast<std::size_t>(maxBase) << (numPipelines - 1)>
        signal, volts, linearVolts, key, gains;

    for (int start = 0; start < numSamples;)
    {
        // While the units move, each base-rate sample has its own.
        const int base = unitsMoving ? 1 : std::min(maxBase, numSamples - start);
        const int count = base * factor, offset = start * factor;
        const auto s = static_cast<std::size_t>(start);
        const std::array unit{dsp::unitCharacter(units[0], spreadRamp[s]),
                              dsp::unitCharacter(units[1], spreadRamp[s])};
        pipeline.path.setUnits(unit[0], unit[1]);

        for (int ch = 0; ch < 2; ++ch)
            pipeline.control.setCellStrength(ch, unit[static_cast<std::size_t>(ch)].cellStrength);

        for (int i = 0; i < count; ++i)
            signal[static_cast<std::size_t>(i)] =
                dsp::Pair{static_cast<double>(left[offset + i]), static_cast<double>(right[offset + i])};

        pipeline.path.inputBlock(signal.data(), volts.data(), linearVolts.data(), count);

        // The internal key is the transformer's output with Drive's gain taken back out, so Drive
        // colours without moving the compression (the transformer's own saturation still reaches
        // the detector).
        for (int b = 0, i = 0; b < base; ++b)
            for (int k = 0; k < factor; ++k, ++i)
            {
                const auto j = static_cast<std::size_t>(i);
                key[j] = external ? dsp::Pair{static_cast<double>(keyLeft[offset + i]),
                                              static_cast<double>(keyRight[offset + i])}
                                  : volts[j] * dsp::AudioPathConstants::unitsPerVolt *
                                        undriveRamp[s + static_cast<std::size_t>(b)];
            }

        pipeline.control.processBlock(key.data(), numDetectors, gains.data(), numMain, count, external);

        // signal and key are free again: the output and the residual.
        pipeline.path.outputBlock(volts.data(), linearVolts.data(), gains.data(), makeupRamp.data() + s,
                                  heatRamp.data() + s, base, factor, signal.data(), key.data());

        for (int i = 0; i < count; ++i)
        {
            const auto out = signal[static_cast<std::size_t>(i)];
            right[offset + i] = static_cast<float>(out[1]);
            left[offset + i] = static_cast<float>(out[0]);
        }

        if (analysing)
            for (int i = 0; i < count; ++i)
            {
                const auto added = key[static_cast<std::size_t>(i)];
                residualRight[offset + i] = static_cast<float>(added[1]);
                residualLeft[offset + i] = static_cast<float>(added[0]);
            }

        for (int b = 0, i = 0; b < base; ++b)
        {
            auto smallest = dsp::splat<dsp::Pair>(1.0);

            for (int k = 0; k < factor; ++k, ++i)
                smallest = dsp::smaller(smallest, gains[static_cast<std::size_t>(i)]);

            gainRamp[0][s + static_cast<std::size_t>(b)] = smallest[0];
            gainRamp[1][s + static_cast<std::size_t>(b)] = smallest[1];
        }

        start += base;
    }

    pipeline.control.flushDenormals();
    pipeline.path.flushDenormals();

    // A non-finite model output resets the pipeline and gives silence for the chunk.
    bool finite = true;

    for (int ch = 0; ch < numMain; ++ch)
        finite = finite && allFinite(pipeline.main.samples(ch), numSamples * factor);

    if (!finite)
    {
        pipeline.control.reset();
        pipeline.path.reset();

        for (int ch = 0; ch < numMain; ++ch)
            FVO::clear(pipeline.main.samples(ch), numSamples * factor);
    }

    for (int ch = 0; ch < numMain; ++ch)
        pipeline.main.down(ch, wet.getWritePointer(ch), numSamples);

    if (analysing)
    {
        bool residualFinite = finite;

        for (int ch = 0; ch < numMain && finite; ++ch)
        {
            pipeline.analysis.down(ch, residualBuffer.getWritePointer(ch), numSamples);
            residualFinite = residualFinite && allFinite(residualBuffer.getReadPointer(ch), numSamples);
        }

        if (!residualFinite)
        {
            pipeline.analysis.reset();

            for (int ch = 0; ch < numMain; ++ch)
                residualBuffer.clear(ch, 0, numSamples);
        }
    }

    // A non-finite value that reached the oversampler would stay in its filters: restart it.
    for (int ch = 0; ch < numMain; ++ch)
    {
        if (!allFinite(wet.getReadPointer(ch), numSamples))
        {
            pipeline.main.reset();
            pipeline.key.reset();

            for (int c = 0; c < numMain; ++c)
                FVO::clear(wet.getWritePointer(c), numSamples);

            break;
        }
    }
}

juce::AudioProcessorEditor* EburklangOptoAudioProcessor::createEditor()
{
    return new EburklangOptoAudioProcessorEditor(*this);
}

void EburklangOptoAudioProcessor::getStateInformation(juce::MemoryBlock& destData)
{
    if (const auto xml = apvts.copyState().createXml())
    {
        // The unit numbers as the panel shows them, 1...25.
        const auto pair = getUnits();
        xml->setAttribute(unitAttributes[0], pair.first + 1);
        xml->setAttribute(unitAttributes[1], pair.second + 1);
        copyXmlToBinary(*xml, destData);
    }
}

void EburklangOptoAudioProcessor::setStateInformation(const void* data, int sizeInBytes)
{
    restoreState(data, sizeInBytes);
}

bool EburklangOptoAudioProcessor::restoreState(const void* data, int sizeInBytes)
{
    // JUCE stores the XML length in the second word and will parse a shorter prefix
    // if the stream ends early. Reject that case even if the prefix looks complete.
    constexpr int headerSize = 8;
    if (data == nullptr || sizeInBytes <= headerSize ||
        juce::ByteOrder::littleEndianInt(static_cast<const char*>(data) + 4) >
            static_cast<juce::uint32>(sizeInBytes - headerSize))
        return false;

    const auto xml = getXmlFromBinary(data, sizeInBytes);
    if (xml == nullptr || !xml->hasTagName(stateType))
        return false;

    const dsp::UnitPair saved{xml->getIntAttribute(unitAttributes[0]) - 1,
                              xml->getIntAttribute(unitAttributes[1]) - 1};

    if (saved.isValid())
    {
        const auto old = getUnits();
        UnitPool::get().hold(saved);
        setUnits(saved);
        UnitPool::get().release(old);
    }

    apvts.replaceState(juce::ValueTree::fromXml(*xml));

    // The CLAP wrapper turns this into params.rescan(CLAP_PARAM_RESCAN_VALUES).
    updateHostDisplay(juce::AudioProcessorListener::ChangeDetails{}.withProgramChanged(true));

    // CLAP hosts prepare the plugin first and load the project's state then. Before the first block
    // nothing can be interrupted, so its oversampling needn't wait, and a render that follows has it
    // from the start.
    if (const auto calls = processCalls.load(); calls == callsAtPrepare.load() && isOversamplingPending())
    {
        idleChange.store(idleNote(calls, effectivePipeline(preparedSampleRate.load(),
                                                           choiceIndex(oversamplingParam, numPipelines))));
        tellLatency(latencies[static_cast<std::size_t>(getActivePipeline())].load());
    }

    return true;
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new EburklangOptoAudioProcessor();
}
