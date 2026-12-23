#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include "PluginProcessor.h"
#include "BrandLookAndFeel.h"
#include "UpdateFooter.h"

// Ceiling knob on the left; output true peak and gain reduction meters on the
// right, with the numbers underneath; Match and Bypass pills above the footer.
class VOLimitEditor : public juce::AudioProcessorEditor,
                      private juce::Timer
{
public:
    explicit VOLimitEditor (VOLimitProcessor&);
    ~VOLimitEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;

private:
    void timerCallback() override;
    void drawMeters (juce::Graphics&);

    VOLimitProcessor& audioProcessor;
    brand::LookAndFeel lnf;

    juce::Slider knob;
    juce::ToggleButton matchButton { "Match" }, bypassButton { "Bypass" };
    UpdateFooter footer;
    juce::TooltipWindow tooltips { this };

    juce::Rectangle<int> meterPanel, knobCaption;
    float levelDb[volimit::kMaxChannels] { -100.0f, -100.0f };
    float maxPeakDb = -200.0f, reductionDb = 0.0f, maxReductionDb = 0.0f, matchDb = 0.0f;
    int channels = 2;

    juce::AudioProcessorValueTreeState::SliderAttachment knobAttachment;
    juce::AudioProcessorValueTreeState::ButtonAttachment matchAttachment, bypassAttachment;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (VOLimitEditor)
};
