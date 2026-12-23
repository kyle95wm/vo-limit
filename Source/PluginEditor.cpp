#include "PluginEditor.h"

namespace
{
constexpr float kMeterFloorDb = -36.0f, kReductionRangeDb = 12.0f;
constexpr int kFps = 30;
constexpr float kFallDb = 20.0f / kFps;   // meters fall back at 20 dB/s
}

VOLimitEditor::VOLimitEditor (VOLimitProcessor& p)
    : AudioProcessorEditor (&p), audioProcessor (p),
      footer (p.updateChecker),
      knobAttachment (p.apvts, VOLimitProcessor::ceilingId, knob),
      matchAttachment (p.apvts, VOLimitProcessor::matchId, matchButton),
      bypassAttachment (p.apvts, VOLimitProcessor::bypassId, bypassButton)
{
    setLookAndFeel (&lnf);

    addAndMakeVisible (knob);   // before styling: the text box takes its look from the parent
    knob.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
    knob.setRotaryParameters (juce::MathConstants<float>::pi * 1.25f,
                              juce::MathConstants<float>::pi * 2.75f, true);
    knob.setTextBoxStyle (juce::Slider::TextBoxBelow, false, 100, 24);
    knob.setTextValueSuffix (" dBTP");
    knob.setDoubleClickReturnValue (true, volimit::kCeilingDefaultDb);
    knob.setVelocityBasedMode (false);
    knob.setTooltip ("No peak goes over this level. Audio below it isn't limited, and nothing is pushed up to meet it.");

    brand::makePill (matchButton, "MATCH OFF", "MATCH ON");
    matchButton.setTooltip ("Puts back the loudness lost to limiting (up to 6 dB, before the limiter, so peaks "
                            "still stay under the ceiling). It settles over the first several seconds of speech. "
                            "MATCH turns red when the limiting is too heavy to make up.");
    addAndMakeVisible (matchButton);

    brand::makePill (bypassButton, "ACTIVE", "BYPASSED");
    bypassButton.setTooltip ("Bypass the processing (also linked to your DAW's bypass).");
    addAndMakeVisible (bypassButton);

    addAndMakeVisible (footer);

    setSize (400, 460);
    timerCallback();
    startTimerHz (kFps);
}

VOLimitEditor::~VOLimitEditor()
{
    setLookAndFeel (nullptr);
}

void VOLimitEditor::timerCallback()
{
    auto& r = audioProcessor.readings;
    channels = juce::jlimit (1, volimit::kMaxChannels, r.channels.load());
    for (int ch = 0; ch < volimit::kMaxChannels; ++ch)
        levelDb[ch] = std::max (volimit::gainToDb (r.outPeak[ch].exchange (0.0f)), levelDb[ch] - kFallDb);
    reductionDb = std::max (r.reduction.exchange (0.0f), std::max (0.0f, reductionDb - kFallDb));
    maxPeakDb = volimit::gainToDb (r.maxTruePeak.load());
    maxReductionDb = r.maxReduction.load();
    matchDb = r.matchDb.load();
    repaint (meterPanel);
}

void VOLimitEditor::mouseDown (const juce::MouseEvent& e)
{
    if (meterPanel.contains (e.getPosition()))
        audioProcessor.resetMaxReadings();
}

void VOLimitEditor::paint (juce::Graphics& g)
{
    g.fillAll (brand::bg);
    brand::drawHeader (g, getLocalBounds(), JucePlugin_Name, UpdateChecker::getCurrentVersion(),
                       juce::String (juce::CharPointer_UTF8 ("True-peak limiter  \xc2\xb7  level matched")));

    g.setColour (brand::textDim);
    g.setFont (juce::FontOptions (brand::captionSize));
    g.drawText ("CEILING", knobCaption, juce::Justification::centred);

    g.setColour (brand::panel);
    g.fillRoundedRectangle (meterPanel.toFloat(), 8.0f);
    drawMeters (g);
}

void VOLimitEditor::drawMeters (juce::Graphics& g)
{
    auto inner = meterPanel.reduced (10, 10);
    auto captions = inner.removeFromTop (18);
    auto numbers = inner.removeFromBottom (60);
    inner.removeFromBottom (10);
    inner.removeFromTop (4);

    const auto scale = inner.removeFromLeft (26);
    const auto grBar = inner.removeFromRight (18);
    inner.removeFromRight (12);
    const auto levels = inner;

    g.setColour (brand::textDim);
    g.setFont (juce::FontOptions (brand::captionSize));
    g.drawText ("OUT", captions.withX (levels.getX()).withWidth (levels.getWidth()), juce::Justification::centred);
    g.drawText ("GR", captions.withX (grBar.getX() - 6).withWidth (grBar.getWidth() + 12), juce::Justification::centred);

    auto yFor = [&] (float db)
    {
        const float t = juce::jlimit (0.0f, 1.0f, 1.0f - db / kMeterFloorDb);
        return (float) levels.getBottom() - t * (float) levels.getHeight();
    };

    g.setFont (juce::FontOptions (10.0f));
    for (float db = 0.0f; db >= kMeterFloorDb; db -= 6.0f)
        g.drawText (juce::String ((int) db),
                    juce::Rectangle<float> ((float) scale.getX(), yFor (db) - 6.0f, (float) scale.getWidth() - 6.0f, 12.0f),
                    juce::Justification::centredRight);

    // Output true peak, one bar per channel.
    const float gap = 4.0f;
    const float barW = ((float) levels.getWidth() - gap * (float) (channels - 1)) / (float) channels;
    for (int ch = 0; ch < channels; ++ch)
    {
        const juce::Rectangle<float> bar ((float) levels.getX() + (float) ch * (barW + gap), (float) levels.getY(),
                                          barW, (float) levels.getHeight());
        g.setColour (brand::track.withAlpha (0.6f));
        g.fillRect (bar);
        if (levelDb[ch] > kMeterFloorDb)
        {
            g.setColour (brand::accent);
            g.fillRect (bar.withTop (yFor (levelDb[ch])));
        }
    }

    // The ceiling.
    g.setColour (brand::warn);
    g.fillRect (juce::Rectangle<float> ((float) levels.getX() - 3.0f, yFor ((float) knob.getValue()) - 0.75f,
                                        (float) levels.getWidth() + 6.0f, 1.5f));

    // Gain reduction, growing down from the top.
    const auto bar = grBar.toFloat();
    g.setColour (brand::track.withAlpha (0.6f));
    g.fillRect (bar);
    if (reductionDb > 0.05f)
    {
        g.setColour (brand::warn);
        g.fillRect (bar.withHeight (bar.getHeight() * std::min (1.0f, reductionDb / kReductionRangeDb)));
    }

    auto line = [&] (const char* caption, const juce::String& value, bool active, juce::Colour ink = brand::textMain)
    {
        const auto row = numbers.removeFromTop (20);
        g.setColour (brand::textDim);
        g.setFont (juce::FontOptions (brand::captionSize));
        g.drawText (caption, row, juce::Justification::centredLeft);
        g.setColour (active ? ink : brand::textDim);
        g.setFont (juce::FontOptions (brand::pillSize, juce::Font::bold));
        g.drawText (value, row, juce::Justification::centredRight);
    };
    const bool heard = maxPeakDb > -100.0f;
    line ("TP MAX", heard ? juce::String (maxPeakDb, 1) : "--", heard);
    line ("GR MAX", maxReductionDb > 0.05f ? "-" + juce::String (maxReductionDb, 1) : "0.0", maxReductionDb > 0.05f);
    line ("MATCH", matchDb > 0.05f ? "+" + juce::String (matchDb, 1) : "0.0", matchDb > 0.05f,
          matchDb > volimit::kMatchMaxDb - 0.05f ? brand::warn : brand::textMain);   // red: at its limit
}

void VOLimitEditor::resized()
{
    auto area = getLocalBounds().reduced (brand::margin);
    area.removeFromTop (brand::headerHeight + 8);

    footer.setBounds (area.removeFromBottom (brand::footerHeight));
    area.removeFromBottom (10);

    auto pills = area.removeFromBottom (36).withSizeKeepingCentre (272, 30);
    matchButton.setBounds (pills.removeFromLeft (130));
    bypassButton.setBounds (pills.removeFromRight (130));
    area.removeFromBottom (14);

    meterPanel = area.removeFromRight (140);
    area.removeFromRight (12);

    auto knobArea = area.withSizeKeepingCentre (area.getWidth(), 236);
    knobCaption = knobArea.removeFromTop (20);
    knob.setBounds (knobArea);
}
