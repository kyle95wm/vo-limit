// Headless tests for VOLimit (run by ctest on every platform in CI).
// Drives the plugin's processor directly, no plugin host needed.
//
// It can also process a real file, to check against other meters:
//   VOLimitTest --render take.wav -12 -18
// writes take_VOLimit-12.wav etc. next to it and prints the readings.

#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_audio_processors/juce_audio_processors.h>
#include "PluginProcessor.h"
#include <cstdio>

namespace
{
int failures = 0;

#define CHECK(cond, ...)                                          \
    do {                                                          \
        if (! (cond)) {                                           \
            ++failures;                                           \
            std::printf ("FAIL %s:%d: ", __FILE__, __LINE__);     \
            std::printf (__VA_ARGS__);                            \
            std::printf ("\n");                                   \
        }                                                         \
    } while (0)

using Buffer = juce::AudioBuffer<float>;
constexpr int kBlock = 512;
constexpr double kPi = juce::MathConstants<double>::pi;

float toDb (double g) { return (float) (20.0 * std::log10 (std::max (g, 1.0e-10))); }

void setParam (VOLimitProcessor& p, const char* id, float plainValue)
{
    auto* param = p.apvts.getParameter (id);
    param->setValueNotifyingHost (param->convertTo0to1 (plainValue));
}

std::unique_ptr<VOLimitProcessor> makeProcessor (double sr = 48000.0, int channels = 2, float ceiling = volimit::kCeilingDefaultDb)
{
    auto p = std::make_unique<VOLimitProcessor>();
    p->setPlayConfigDetails (channels, channels, sr, kBlock);
    setParam (*p, VOLimitProcessor::ceilingId, ceiling);   // before preparing: later changes glide over 50 ms
    p->prepareToPlay (sr, kBlock);
    return p;
}

void process (VOLimitProcessor& p, Buffer& audio, int from, int to)
{
    juce::MidiBuffer midi;
    for (int start = from; start < to; start += kBlock)
    {
        Buffer view (audio.getArrayOfWritePointers(), audio.getNumChannels(), start, std::min (kBlock, to - start));
        p.processBlock (view, midi);
    }
}

Buffer processed (VOLimitProcessor& p, const Buffer& in)
{
    Buffer out (in);
    process (p, out, 0, out.getNumSamples());
    return out;
}

// Speech-like: a buzzy voice in syllables of varying level, with consonant
// clicks and pauses between lines. Channels differ, so linking is exercised.
Buffer makeSpeech (double sr, int channels, double seconds, float peakDb, int seed = 1)
{
    juce::Random random (seed);
    const int n = (int) (seconds * sr);
    Buffer b (channels, n);
    b.clear();
    double phase = 0.0;
    int i = 0;
    while (i < n)
    {
        const bool pause = random.nextInt (9) == 0;
        const int len = (int) (sr * (pause ? 0.5 : 0.12 + 0.12 * random.nextFloat()));
        const double level = std::pow (10.0, -12.0 * random.nextFloat() / 20.0);
        const double f0 = 95.0 + 50.0 * random.nextFloat();
        const bool click = random.nextInt (3) == 0;
        for (int k = 0; k < len && i < n; ++k, ++i)
        {
            if (pause) continue;
            phase += f0 / sr;
            double v = 0.0;
            for (int h = 1; h <= 24; ++h) v += std::cos (2.0 * kPi * h * phase + h * h * 0.35) / h;
            v *= level * std::pow (std::sin (kPi * k / len), 2.0);
            if (click && k < (int) (0.004 * sr)) v += 3.0 * (random.nextFloat() - 0.5f);
            for (int ch = 0; ch < channels; ++ch) b.setSample (ch, i, (float) (ch == 0 ? v : 0.7 * v));
        }
    }
    b.applyGain (std::pow (10.0f, peakDb / 20.0f) / b.getMagnitude (0, n));
    return b;
}

// An independent true-peak meter: 16x, 96 taps, Hann window, double precision.
float truePeakDb (const Buffer& b, int from = 0)
{
    static constexpr int L = 16, half = 48;   // static: MSVC needs it to use them in the lambda
    static const auto coef = []
    {
        std::vector<std::vector<double>> c ((size_t) L, std::vector<double> ((size_t) half * 2));
        for (int p = 0; p < L; ++p)
            for (int i = 0; i < half * 2; ++i)
            {
                const double t = (double) p / L - (i - half + 1);
                const double s = std::abs (t) < 1e-12 ? 1.0 : std::sin (kPi * t) / (kPi * t);
                c[(size_t) p][(size_t) i] = std::abs (t) >= half ? 0.0 : s * 0.5 * (1.0 + std::cos (kPi * t / half));
            }
        return c;
    }();
    const float samplePeak = b.getMagnitude (from, b.getNumSamples() - from);
    double peak = samplePeak;
    for (int ch = 0; ch < b.getNumChannels(); ++ch)
    {
        const float* x = b.getReadPointer (ch);
        for (int n = std::max (from, half); n < b.getNumSamples() - half; ++n)
        {
            if (std::max (std::abs (x[n]), std::abs (x[n + 1])) < 0.4f * samplePeak) continue;
            for (int p = 1; p < L; ++p)
            {
                double acc = 0.0;
                for (int i = 0; i < half * 2; ++i) acc += coef[(size_t) p][(size_t) i] * x[n + i - half + 1];
                peak = std::max (peak, std::abs (acc));
            }
        }
    }
    return toDb (peak);
}

// Integrated loudness, BS.1770-4 (both gates).
double lufs (const Buffer& b, double sr, int from = 0)
{
    const int hop = (int) std::round (0.1 * sr);
    std::vector<double> hops ((size_t) ((b.getNumSamples() - from) / hop), 0.0), blocks;
    for (int ch = 0; ch < b.getNumChannels(); ++ch)
    {
        volimit::KWeighting k;
        k.prepare (sr);
        for (size_t h = 0; h < hops.size(); ++h)
            for (int i = 0; i < hop; ++i)
            {
                const double y = k.process (b.getSample (ch, from + (int) h * hop + i));
                hops[h] += y * y / hop;
            }
    }
    for (size_t h = 3; h < hops.size(); ++h) blocks.push_back (0.25 * (hops[h] + hops[h - 1] + hops[h - 2] + hops[h - 3]));
    auto meanAbove = [&] (double gate)
    {
        double sum = 0.0; int n = 0;
        for (double p : blocks) if (p > gate) { sum += p; ++n; }
        return n > 0 ? sum / n : 1.0e-12;
    };
    const double absGate = volimit::lufsToPow (-70.0);
    return -0.691 + 10.0 * std::log10 (meanAbove (std::max (absGate, 0.1 * meanAbove (absGate))));
}

// -----------------------------------------------------------------------------
void testCeilingIsNeverExceeded (double sr)
{
    for (int channels : { 1, 2 })   // the clicks are noise right up to Nyquist, the hardest case
        for (float ceiling : { 0.0f, -6.0f, -15.0f, -24.0f })
        {
            auto p = makeProcessor (sr, channels, ceiling);
            const float tp = truePeakDb (processed (*p, makeSpeech (sr, channels, 6.0, 3.0f)));
            CHECK (tp <= ceiling, "%.0f Hz, %d ch: true peak %.3f is over the %.1f ceiling", sr, channels, tp, ceiling);
        }
}

void testInterSamplePeaksAreCaught()
{
    // A quarter-rate sine sampled 45 degrees off its crests: samples read 3 dB low.
    auto p = makeProcessor();
    Buffer in (2, 48000);
    for (int i = 0; i < in.getNumSamples(); ++i)
        for (int ch = 0; ch < 2; ++ch) in.setSample (ch, i, (float) std::sin (kPi * 0.5 * i + kPi * 0.25));
    CHECK (in.getMagnitude (0, 48000) < 0.708f, "test signal should have samples at -3 dBFS");
    const auto out = processed (*p, in);
    const float tp = truePeakDb (out);
    CHECK (tp <= -6.0f && tp > -6.3f, "inter-sample peaks should be held at -6 dBTP, got %.3f", tp);
}

void testMovingTheKnobStaysUnderTheHigherCeiling()
{
    auto p = makeProcessor();
    auto audio = makeSpeech (48000.0, 2, 8.0, 0.0f);
    setParam (*p, VOLimitProcessor::ceilingId, -4.0f);
    p->prepareToPlay (48000.0, kBlock);
    const int n = audio.getNumSamples();
    for (int start = 0, k = 0; start < n; start += 4800, ++k)
    {
        setParam (*p, VOLimitProcessor::ceilingId, k % 2 == 0 ? -4.0f : -20.0f);
        process (*p, audio, start, std::min (n, start + 4800));
    }
    CHECK (truePeakDb (audio) <= -4.0f, "true peak %.3f while the ceiling moves between -4 and -20", truePeakDb (audio));
}

void testAudioUnderTheCeilingIsUntouched()
{
    // Peaks at -10 dBFS, ceiling at -6, Match on: bit for bit the input, just later.
    for (int channels : { 1, 2 })
    {
        auto p = makeProcessor (48000.0, channels);
        const auto in = makeSpeech (48000.0, channels, 5.0, -10.0f);
        const auto out = processed (*p, in);
        const int latency = p->getLatencySamples();
        int different = 0;
        for (int ch = 0; ch < channels; ++ch)
            for (int i = latency; i < in.getNumSamples(); ++i)
                different += out.getSample (ch, i) != in.getSample (ch, i - latency);
        CHECK (different == 0, "%d samples changed although nothing crossed the ceiling", different);
    }
}

void testUnityAgainAfterLimiting()
{
    auto p = makeProcessor();
    setParam (*p, VOLimitProcessor::matchId, 0.0f);
    auto in = makeSpeech (48000.0, 2, 16.0, -10.0f);
    for (int i = 0; i < 48000; ++i) for (int ch = 0; ch < 2; ++ch) in.setSample (ch, i, in.getSample (ch, i) * 6.0f);
    const auto out = processed (*p, in);
    const int latency = p->getLatencySamples();
    float worst = 0.0f;
    for (int i = 48000 * 12; i < in.getNumSamples(); ++i)
        worst = std::max (worst, std::abs (out.getSample (0, i) - in.getSample (0, i - latency)));
    CHECK (worst < 1.0e-6f, "gain hasn't returned to unity after a loud passage (error %g)", worst);
}

void testMaxReadingsHold()
{
    // Promise: GR MAX and TP MAX hold the highest value until they're reset.
    auto p = makeProcessor();
    setParam (*p, VOLimitProcessor::matchId, 0.0f);
    auto tone = [] (float gain)
    {
        Buffer b (2, 48000);
        for (int ch = 0; ch < 2; ++ch)
            for (int i = 0; i < b.getNumSamples(); ++i)
                b.setSample (ch, i, gain * (float) std::sin (2.0 * kPi * 1000.0 * i / 48000.0));
        return b;
    };
    auto& r = p->readings;
    processed (*p, tone (1.0f));
    const float gr = r.maxReduction.load(), tp = r.maxTruePeak.load();
    CHECK (gr > 5.0f && gr < 7.5f, "0 dBFS into a -6 ceiling gave GR MAX %.2f", gr);

    for (int i = 0; i < 5; ++i) processed (*p, tone (0.1f));   // the slow release lets go; the maximum stays
    r.reduction.exchange (0.0f);
    processed (*p, tone (0.1f));
    CHECK (r.reduction.load() < 0.1f, "the live reading should have fallen back (%.2f)", r.reduction.load());
    CHECK (r.maxReduction.load() >= gr && r.maxTruePeak.load() >= tp, "the maximum readings should hold");

    p->resetMaxReadings();
    CHECK (r.maxReduction.load() <= 0.0f && r.maxTruePeak.load() <= 0.0f, "reset should clear the maximums, even when stopped");

    setParam (*p, VOLimitProcessor::bypassId, 1.0f);
    processed (*p, tone (0.0f));   // let the bypass fade finish
    p->resetMaxReadings();
    processed (*p, tone (1.0f));
    CHECK (r.maxReduction.load() <= 0.0f, "no gain reduction should be held while bypassed");
}

void testMatchKeepsTheLoudness (double sr, int channels, float shave)
{
    for (float peakDb : { -11.0f, -1.0f })
    {
        const auto in = makeSpeech (sr, channels, 60.0, peakDb);
        const int from = (int) (15.0 * sr);
        const double before = lufs (in, sr, from);

        auto p = makeProcessor (sr, channels, peakDb - shave);
        setParam (*p, VOLimitProcessor::matchId, 0.0f);
        const double off = lufs (processed (*p, in), sr, from) - before;

        p = makeProcessor (sr, channels, peakDb - shave);
        const auto out = processed (*p, in);
        const double on = lufs (out, sr, from) - before;

        if (channels == 1 && sr == 48000.0)
            std::printf ("peaks %.0f, shave %.0f dB: Match off %+.2f LU, on %+.2f LU (gain %+.2f dB)\n",
                         peakDb, shave, off, on, p->readings.matchDb.load());
        CHECK (off < 0.0, "limiting should lose loudness with Match off (%.2f LU)", off);
        CHECK (std::abs (on) < 0.3, "%.0f Hz, %d ch, %.0f dB shaved: output is %+.2f LU from the input", sr, channels, shave, on);
        const float tp = truePeakDb (out);
        CHECK (tp <= peakDb - shave, "Match pushed a peak to %.3f, over the %.1f ceiling", tp, peakDb - shave);
    }
}

void testMatchIsRememberedAndBounded()
{
    auto a = makeProcessor();
    const auto in = makeSpeech (48000.0, 2, 30.0, 0.0f);
    setParam (*a, VOLimitProcessor::ceilingId, -10.0f);
    processed (*a, in);
    const float learned = a->readings.matchDb.load();
    CHECK (learned > 0.2f, "Match learned nothing (%.2f dB)", learned);

    juce::MemoryBlock state;
    a->getStateInformation (state);
    for (bool restoreFirst : { true, false })     // hosts do it in either order
    {
        VOLimitProcessor b;
        b.setPlayConfigDetails (2, 2, 48000.0, kBlock);
        if (restoreFirst) b.setStateInformation (state.getData(), (int) state.getSize());
        b.prepareToPlay (48000.0, kBlock);
        if (! restoreFirst) b.setStateInformation (state.getData(), (int) state.getSize());
        Buffer silence (2, 96000);
        silence.clear();
        process (b, silence, 0, silence.getNumSamples());
        CHECK (std::abs (b.readings.matchDb.load() - learned) < 0.05f, "reopened session starts at %.2f dB, not %.2f", b.readings.matchDb.load(), learned);
    }

    // Squashed far beyond what can be matched: the gain stops at +6 dB.
    auto c = makeProcessor (48000.0, 2, -24.0f);
    const auto out = processed (*c, in);
    CHECK (c->readings.matchDb.load() <= volimit::kMatchMaxDb + 0.001f, "Match gain went over its limit");
    CHECK (truePeakDb (out) <= -24.0f, "true peak %.3f at the deepest ceiling", truePeakDb (out));
}

void testBypassIsBitExact()
{
    auto p = makeProcessor();
    setParam (*p, VOLimitProcessor::ceilingId, -20.0f);
    auto in = makeSpeech (48000.0, 2, 4.0, 0.0f);
    Buffer out (in);
    process (*p, out, 0, 96000);
    setParam (*p, VOLimitProcessor::bypassId, 1.0f);
    process (*p, out, 96000, out.getNumSamples());
    int different = 0;
    for (int i = 96000 + 4800; i < in.getNumSamples(); ++i)
        different += out.getSample (0, i) != in.getSample (0, i - p->getLatencySamples());
    CHECK (different == 0, "bypass isn't bit-exact (%d samples differ)", different);
    CHECK (p->getBypassParameter() == p->apvts.getParameter (VOLimitProcessor::bypassId),
           "host bypass should be the internal Bypass parameter");
}

void testSwitchingIsClickFree()
{
    // On a 100 Hz sine, any jump between samples beyond the sine's own slope is a click.
    auto p = makeProcessor();
    setParam (*p, VOLimitProcessor::ceilingId, -12.0f);
    Buffer audio (2, 48000 * 6);
    for (int i = 0; i < audio.getNumSamples(); ++i)
        for (int ch = 0; ch < 2; ++ch) audio.setSample (ch, i, 0.5f * (float) std::sin (2.0 * kPi * 100.0 * i / 48000.0));
    process (*p, audio, 0, 48000 * 3);
    setParam (*p, VOLimitProcessor::bypassId, 1.0f);
    process (*p, audio, 48000 * 3, 48000 * 4);
    setParam (*p, VOLimitProcessor::bypassId, 0.0f);
    process (*p, audio, 48000 * 4, 48000 * 5);
    setParam (*p, VOLimitProcessor::matchId, 0.0f);
    process (*p, audio, 48000 * 5, 48000 * 6);
    float jump = 0.0f;
    for (int i = 24000; i < audio.getNumSamples(); ++i)
        jump = std::max (jump, std::abs (audio.getSample (0, i) - audio.getSample (0, i - 1)));
    CHECK (jump < 0.5f * (float) (2.0 * kPi * 100.0 / 48000.0) * 1.15f, "switching makes a click (jump %f)", jump);
}

void testBadInputDoesNotStick()
{
    auto p = makeProcessor();
    auto in = makeSpeech (48000.0, 2, 2.0, 0.0f);
    in.setSample (0, 1000, std::numeric_limits<float>::quiet_NaN());
    in.setSample (1, 2000, std::numeric_limits<float>::infinity());
    const auto out = processed (*p, in);
    bool finite = true;
    for (int i = 0; i < out.getNumSamples(); ++i) finite = finite && std::isfinite (out.getSample (0, i)) && std::isfinite (out.getSample (1, i));
    CHECK (finite && out.getMagnitude (48000, 48000) > 0.05f, "a NaN or infinity in the input broke the output");
}

void testStateRoundTrip()
{
    auto a = makeProcessor();
    setParam (*a, VOLimitProcessor::ceilingId, -13.5f);
    setParam (*a, VOLimitProcessor::matchId, 0.0f);
    setParam (*a, VOLimitProcessor::bypassId, 1.0f);
    juce::MemoryBlock state;
    a->getStateInformation (state);

    auto b = makeProcessor();
    b->setStateInformation (state.getData(), (int) state.getSize());
    CHECK (std::abs (b->apvts.getRawParameterValue (VOLimitProcessor::ceilingId)->load() + 13.5f) < 0.01f, "ceiling not restored");
    CHECK (b->apvts.getRawParameterValue (VOLimitProcessor::matchId)->load() < 0.5f, "match not restored");
    CHECK (b->apvts.getRawParameterValue (VOLimitProcessor::bypassId)->load() > 0.5f, "bypass not restored");
}

void testVersionCompare()
{
    CHECK (UpdateChecker::compareVersions ("v1.2.0", "1.1.9") > 0, "v1.2.0 > 1.1.9");
    CHECK (UpdateChecker::compareVersions ("1.0", "1.0.0") == 0, "1.0 == 1.0.0");
    CHECK (UpdateChecker::compareVersions ("0.9.10", "0.10.0") < 0, "0.9.10 < 0.10.0");
    CHECK (UpdateChecker::compareVersions ("1.0.0-beta", "1.0.0") == 0, "pre-release suffix ignored");
}

void testEditorOpens()
{
    // Constructs the editor (and the shared footer) without showing it.
   #if JUCE_LINUX
    if (juce::SystemStats::getEnvironmentVariable ("DISPLAY", {}).isEmpty())
    {
        std::printf ("Skipping editor test: no X display.\n");
        return;
    }
   #endif
    auto p = makeProcessor();
    std::unique_ptr<juce::AudioProcessorEditor> editor (p->createEditor());
    CHECK (editor != nullptr && editor->getWidth() > 0, "editor failed to open");
}

int renderFile (const juce::File& file, const juce::StringArray& ceilings)
{
    juce::AudioFormatManager formats;
    formats.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
    if (reader == nullptr || reader->numChannels > 2)
    {
        std::fprintf (stderr, "Can't read %s as a mono or stereo file\n", file.getFullPathName().toRawUTF8());
        return 1;
    }
    const double sr = reader->sampleRate;
    Buffer in ((int) reader->numChannels, (int) reader->lengthInSamples);
    reader->read (in.getArrayOfWritePointers(), in.getNumChannels(), 0, in.getNumSamples());
    std::printf ("input:        %6.2f LUFS  %6.2f dBTP\n", lufs (in, sr), truePeakDb (in));

    for (const auto& c : ceilings)
    {
        auto p = makeProcessor (sr, in.getNumChannels(), c.getFloatValue());
        const auto out = processed (*p, in);
        std::printf ("ceiling %4s: %6.2f LUFS  %6.2f dBTP  match %+.2f dB\n", c.toRawUTF8(), lufs (out, sr), truePeakDb (out), p->readings.matchDb.load());

        const auto dest = file.getSiblingFile (file.getFileNameWithoutExtension() + "_VOLimit" + c + ".wav");
        dest.deleteFile();
        std::unique_ptr<juce::OutputStream> stream (dest.createOutputStream());
        juce::WavAudioFormat wav;
        auto writer = stream == nullptr ? nullptr
                                        : wav.createWriterFor (stream, juce::AudioFormatWriterOptions {}
                                                                           .withSampleRate (sr)
                                                                           .withNumChannels (out.getNumChannels())
                                                                           .withBitsPerSample (24));
        if (writer == nullptr || ! writer->writeFromAudioSampleBuffer (out, 0, out.getNumSamples()))
        {
            std::fprintf (stderr, "Couldn't write %s\n", dest.getFullPathName().toRawUTF8());
            return 1;
        }
    }
    return 0;
}
} // namespace

int main (int argc, char** argv)
{
    const juce::ScopedJuceInitialiser_GUI gui;

    if (argc > 3 && juce::String (argv[1]) == "--render")
        return renderFile (juce::File::getCurrentWorkingDirectory().getChildFile (argv[2]), juce::StringArray (argv + 3, argc - 3));

    // Groups don't depend on each other, so ctest can run them at the same time.
    const juce::String group = argc > 1 ? argv[1] : "all";
    const bool all = group == "all";
    bool ran = false;
    auto runs = [&] (const char* name) { const bool r = all || group == name; ran = ran || r; return r; };

    for (double sr : { 44100.0, 48000.0, 96000.0 })
    {
        const auto rate = juce::String (juce::roundToInt (sr));
        if (runs (("ceiling" + rate).toRawUTF8())) testCeilingIsNeverExceeded (sr);
        for (int channels : { 1, 2 })
            for (int shave : { 2, 4 })
                if (runs (("match" + rate + (channels == 1 ? "mono" : "stereo") + juce::String (shave)).toRawUTF8()))
                    testMatchKeepsTheLoudness (sr, channels, (float) shave);
    }
    if (runs ("memory")) testMatchIsRememberedAndBounded();
    if (runs ("basics"))
    {
        testInterSamplePeaksAreCaught();
        testMovingTheKnobStaysUnderTheHigherCeiling();
        testAudioUnderTheCeilingIsUntouched();
        testUnityAgainAfterLimiting();
        testMaxReadingsHold();
        testBypassIsBitExact();
        testSwitchingIsClickFree();
        testBadInputDoesNotStick();
        testStateRoundTrip();
        testVersionCompare();
        testEditorOpens();
    }
    CHECK (ran, "unknown test group %s", group.toRawUTF8());

    if (failures == 0)
        std::printf ("VOLimit tests passed (%s).\n", group.toRawUTF8());
    return failures == 0 ? 0 : 1;
}
