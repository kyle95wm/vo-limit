// Renders the plugin editor to a PNG without a host, for the README.
//   cmake -B build -DVO_LIMIT_BUILD_SCREENSHOT_TOOL=ON && cmake --build build --target VOLimitScreenshot
//   ./build/VOLimitScreenshot_artefacts/Release/VOLimitScreenshot docs/screenshot.png
#include <juce_gui_basics/juce_gui_basics.h>
#include "PluginProcessor.h"
#include <cstdio>

int main (int argc, char** argv)
{
    const juce::ScopedJuceInitialiser_GUI gui;

    const juce::File out = juce::File::getCurrentWorkingDirectory()
                               .getChildFile (argc > 1 ? argv[1] : "docs/screenshot.png");

    VOLimitProcessor processor;
    // Run a voice-like signal through it, so the meters show it working.
    processor.setPlayConfigDetails (2, 2, 48000.0, 512);
    auto* ceiling = processor.apvts.getParameter (VOLimitProcessor::ceilingId);
    ceiling->setValueNotifyingHost (ceiling->convertTo0to1 (-14.0f));
    processor.prepareToPlay (48000.0, 512);
    juce::AudioBuffer<float> block (2, 512);
    juce::MidiBuffer midi;
    auto play = [&] (int numBlocks)
    {
        static int t = 0;
        for (int b = 0; b < numBlocks; ++b)
        {
            for (int i = 0; i < 512; ++i, ++t)
            {
                const double phase = juce::MathConstants<double>::twoPi * 120.0 * t / 48000.0;
                double v = 0.0;
                for (int h = 1; h <= 10; ++h) v += std::cos (h * phase) / h;
                v *= 0.08 * (0.35 + 0.65 * std::pow (std::sin (juce::MathConstants<double>::pi * t / 48000.0), 2.0));
                block.setSample (0, i, (float) v);
                block.setSample (1, i, (float) (0.9 * v));
            }
            processor.processBlock (block, midi);
        }
    };
    play (30 * 94);

    std::unique_ptr<juce::AudioProcessorEditor> editor (processor.createEditor());
    editor->setVisible (true);

    // Let the editor's update check finish (up to 5 s) so the shot shows a settled state.
    for (int i = 0; i < 50 && processor.updateChecker.getResult().status == UpdateChecker::Status::checking; ++i)
        juce::MessageManager::getInstance()->runDispatchLoopUntil (100);
    juce::MessageManager::getInstance()->runDispatchLoopUntil (100); // one more UI refresh

    play (52);   // stop on a loud syllable
    juce::MessageManager::getInstance()->runDispatchLoopUntil (40);

    const auto image = editor->createComponentSnapshot (editor->getLocalBounds(), true, 2.0f);

    out.getParentDirectory().createDirectory();
    out.deleteFile();
    juce::FileOutputStream stream (out);
    juce::PNGImageFormat png;
    if (! stream.openedOk() || ! png.writeImageToStream (image, stream))
    {
        std::fprintf (stderr, "Couldn't write %s\n", out.getFullPathName().toRawUTF8());
        return 1;
    }
    std::printf ("Wrote %s (%dx%d)\n", out.getFullPathName().toRawUTF8(), image.getWidth(), image.getHeight());
    return 0;
}
