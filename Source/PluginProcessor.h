#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "UpdateChecker.h"
#include "VOLimitDSP.h"

// VOLimit: one Ceiling knob on a true-peak limiter that adds no gain of its own,
// plus Match, which restores the loudness lost to limiting (see VOLimitDSP.h).
class VOLimitProcessor : public juce::AudioProcessor
{
public:
    VOLimitProcessor();
    ~VOLimitProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    void reset() override;
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using AudioProcessor::processBlock;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    const juce::String getName() const override { return JucePlugin_Name; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& destData) override;
    void setStateInformation (const void* data, int sizeInBytes) override;

    juce::AudioProcessorParameter* getBypassParameter() const override { return bypassParam; }

    juce::AudioProcessorValueTreeState apvts;
    UpdateChecker updateChecker;

    // Parameter IDs are part of saved sessions and automation: never rename
    // one after a release (add a new ID instead).
    static constexpr const char* ceilingId = "ceiling";
    static constexpr const char* matchId   = "match";
    static constexpr const char* bypassId  = "bypass";

    // Written by the audio thread, read by the editor.
    struct Readings
    {
        std::atomic<float> outPeak[volimit::kMaxChannels] {};   // true peak since last read (linear)
        std::atomic<float> maxTruePeak { 0.0f };                // since the last reset (linear)
        std::atomic<float> reduction { 0.0f };                  // max since last read, dB (positive)
        std::atomic<float> maxReduction { 0.0f };               // since the last reset, dB (positive)
        std::atomic<float> matchDb { 0.0f };                    // gain Match is applying now
        std::atomic<int> channels { 2 };
    };
    Readings readings;
    // Stored directly (not on the next block), so it also works while the host is stopped.
    void resetMaxReadings() noexcept { readings.maxTruePeak.store (0.0f); readings.maxReduction.store (0.0f); }

private:
    static juce::AudioProcessorValueTreeState::ParameterLayout createLayout();
    void clearAudio() noexcept;

    std::atomic<float>* ceilingParam = nullptr;
    std::atomic<float>* matchParam = nullptr;
    juce::AudioParameterBool* bypassParam = nullptr;

    volimit::TruePeakLimiter limiter;
    volimit::LoudnessMatcher matcher;
    volimit::TruePeakLimiter::Interp outMeter[volimit::kMaxChannels];
    std::vector<float> dryDelay[volimit::kMaxChannels];
    int dryPos = 0;

    juce::SmoothedValue<float> ceilingDb { volimit::kCeilingDefaultDb };
    juce::SmoothedValue<float> bypassMix { 0.0f };              // 0 = processed, 1 = dry
    float matchGainDb = 0.0f, matchCoef = 0.0f;                 // gain applied, gliding to its target
    float learnedAtCeiling = volimit::kCeilingDefaultDb;

    // The learned match gain is saved with the session. Hand-over between threads:
    std::atomic<float> learnedMatchDb { 0.0f };                 // audio -> state
    std::atomic<float> restoredMatchDb { -1.0f };               // state -> audio, -1 = nothing new

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VOLimitProcessor)
};
