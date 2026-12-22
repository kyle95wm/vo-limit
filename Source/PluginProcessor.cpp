#include "PluginProcessor.h"
#include "PluginEditor.h"

namespace
{
const juce::Identifier learnedMatchProperty { "learnedMatchDb" };

void raise (std::atomic<float>& a, float v) noexcept
{
    if (v > a.load (std::memory_order_relaxed)) a.store (v, std::memory_order_relaxed);
}
} // namespace

VOLimitProcessor::VOLimitProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "VOLimit", createLayout())
{
    ceilingParam = apvts.getRawParameterValue (ceilingId);
    matchParam = apvts.getRawParameterValue (matchId);
    bypassParam = dynamic_cast<juce::AudioParameterBool*> (apvts.getParameter (bypassId));
    jassert (ceilingParam != nullptr && matchParam != nullptr && bypassParam != nullptr);
}

juce::AudioProcessorValueTreeState::ParameterLayout VOLimitProcessor::createLayout()
{
    juce::AudioProcessorValueTreeState::ParameterLayout layout;

    layout.add (std::make_unique<juce::AudioParameterFloat> (
        juce::ParameterID { ceilingId, 1 }, "Ceiling",
        juce::NormalisableRange<float> (volimit::kCeilingMinDb, volimit::kCeilingMaxDb, 0.1f),
        volimit::kCeilingDefaultDb,
        juce::AudioParameterFloatAttributes()
            .withLabel ("dBTP")
            .withStringFromValueFunction ([] (float v, int) { return juce::String (v, 1); })));

    layout.add (std::make_unique<juce::AudioParameterBool> (
        juce::ParameterID { matchId, 1 }, "Match", true));

    layout.add (std::make_unique<juce::AudioParameterBool> (
        juce::ParameterID { bypassId, 1 }, "Bypass", false));

    return layout;
}

bool VOLimitProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto& out = layouts.getMainOutputChannelSet();
    if (out != juce::AudioChannelSet::mono() && out != juce::AudioChannelSet::stereo())
        return false;
    return out == layouts.getMainInputChannelSet();
}

void VOLimitProcessor::prepareToPlay (double sampleRate, int)
{
    limiter.prepare (sampleRate, getTotalNumOutputChannels());
    matcher.prepare (sampleRate);
    for (auto& d : dryDelay) d.assign ((size_t) limiter.getLatency(), 0.0f);
    setLatencySamples (limiter.getLatency());

    ceilingDb.reset (sampleRate, 0.05);
    bypassMix.reset (sampleRate, 0.02);
    matchCoef = (float) std::exp (-1.0 / (0.15 * sampleRate));
    clearAudio();
}

void VOLimitProcessor::reset() { clearAudio(); }

// Clears everything that sounds, and jumps to the current settings. What Match
// has learned is kept: a stop, a seek or a bounce starts already matched.
void VOLimitProcessor::clearAudio() noexcept
{
    limiter.reset();
    matcher.clearBlocks();
    for (auto& m : outMeter) m.reset();
    for (auto& d : dryDelay) std::fill (d.begin(), d.end(), 0.0f);
    dryPos = 0;
    ceilingDb.setCurrentAndTargetValue (ceilingParam->load());
    bypassMix.setCurrentAndTargetValue (bypassParam->get() ? 1.0f : 0.0f);
    matchGainDb = matchParam->load() > 0.5f ? learnedMatchDb.load() : 0.0f;
}

void VOLimitProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;

    for (int ch = getTotalNumInputChannels(); ch < getTotalNumOutputChannels(); ++ch)
        buffer.clear (ch, 0, buffer.getNumSamples());

    const int numCh = std::min (buffer.getNumChannels(), volimit::kMaxChannels);
    const int numSamples = buffer.getNumSamples();
    const int delayLength = (int) dryDelay[0].size();
    if (numCh == 0 || delayLength == 0) return;

    const float ceilingNow = ceilingParam->load();
    const bool matching = matchParam->load() > 0.5f;
    ceilingDb.setTargetValue (ceilingNow);
    bypassMix.setTargetValue (bypassParam->get() ? 1.0f : 0.0f);

    if (const float restored = restoredMatchDb.exchange (-1.0f); restored >= 0.0f)
    {
        matcher.setLearnedDb (restored);
        learnedAtCeiling = ceilingNow;
    }
    if (std::abs (ceilingNow - learnedAtCeiling) > 0.05f)
    {
        matcher.relearn();
        learnedAtCeiling = ceilingNow;
    }
    if (clearMaxPeak.exchange (false)) readings.maxTruePeak.store (0.0f);

    float* data[volimit::kMaxChannels] {};
    for (int ch = 0; ch < numCh; ++ch) data[ch] = buffer.getWritePointer (ch);

    float ceilingGain = volimit::dbToGain (ceilingDb.getCurrentValue() - volimit::kCeilingMarginDb);
    float matchGain = volimit::dbToGain (matchGainDb);
    float maxReduction = 0.0f, peaks[volimit::kMaxChannels] {};

    for (int i = 0; i < numSamples; ++i)
    {
        float dry[volimit::kMaxChannels] {}, wet[volimit::kMaxChannels] {};

        if (ceilingDb.isSmoothing())
            ceilingGain = volimit::dbToGain (ceilingDb.getNextValue() - volimit::kCeilingMarginDb);

        const float matchTarget = matching ? matcher.getLearnedDb() : 0.0f;
        if (std::abs (matchGainDb - matchTarget) > 0.0f)
        {
            matchGainDb = matchTarget + matchCoef * (matchGainDb - matchTarget);
            if (std::abs (matchGainDb - matchTarget) < 1.0e-4f) matchGainDb = matchTarget;
            matchGain = volimit::dbToGain (matchGainDb);
        }

        for (int ch = 0; ch < numCh; ++ch)
        {
            float x = data[ch][i];
            if (! std::isfinite (x)) x = 0.0f;       // one bad sample must not stick in the filters
            auto& slot = dryDelay[ch][(size_t) dryPos];
            dry[ch] = slot;
            slot = x;
            wet[ch] = x * matchGain;
        }
        dryPos = (dryPos + 1) % delayLength;

        limiter.processFrame (wet, numCh, ceilingGain);
        matcher.push (dry, wet, numCh, matching);
        maxReduction = std::max (maxReduction, limiter.getReductionDb());

        const float mix = bypassMix.getNextValue();
        for (int ch = 0; ch < numCh; ++ch)
        {
            const float y = mix <= 0.0f ? wet[ch] : mix >= 1.0f ? dry[ch] : wet[ch] + mix * (dry[ch] - wet[ch]);
            data[ch][i] = y;
            peaks[ch] = std::max (peaks[ch], outMeter[ch].push (y));
        }
    }

    const bool bypassed = bypassMix.getCurrentValue() >= 1.0f;
    learnedMatchDb.store (matcher.getLearnedDb());
    readings.channels.store (numCh);
    readings.matchDb.store (matchGainDb);
    raise (readings.reduction, bypassed ? 0.0f : maxReduction);
    for (int ch = 0; ch < numCh; ++ch)
    {
        raise (readings.outPeak[ch], peaks[ch]);
        raise (readings.maxTruePeak, peaks[ch]);
    }
}

void VOLimitProcessor::getStateInformation (juce::MemoryBlock& destData)
{
    auto state = apvts.copyState();
    state.setProperty (learnedMatchProperty, learnedMatchDb.load(), nullptr);
    if (auto xml = state.createXml())
        copyXmlToBinary (*xml, destData);
}

void VOLimitProcessor::setStateInformation (const void* data, int sizeInBytes)
{
    if (auto xml = getXmlFromBinary (data, sizeInBytes))
        if (xml->hasTagName (apvts.state.getType()))
        {
            const auto state = juce::ValueTree::fromXml (*xml);
            const float learned = juce::jlimit (0.0f, volimit::kMatchMaxDb, (float) state.getProperty (learnedMatchProperty, 0.0f));
            apvts.replaceState (state);
            learnedMatchDb.store (learned);
            restoredMatchDb.store (learned);
        }
}

juce::AudioProcessorEditor* VOLimitProcessor::createEditor()
{
    return new VOLimitEditor (*this);
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new VOLimitProcessor();
}
