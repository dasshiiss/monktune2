#include "PluginProcessor.h"
#include "PluginEditor.h"

MonkTuneAudioProcessor::MonkTuneAudioProcessor()
    : AudioProcessor (BusesProperties()
        .withInput ("Input", juce::AudioChannelSet::stereo(), true)
        .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      parameters (*this, nullptr, "PARAMETERS", createParameterLayout())
{
}

juce::AudioProcessorValueTreeState::ParameterLayout MonkTuneAudioProcessor::createParameterLayout()
{
    using P = juce::AudioProcessorValueTreeState;
    std::vector<std::unique_ptr<juce::RangedAudioParameter>> p;
    p.push_back (std::make_unique<juce::AudioParameterFloat> ("speed", "Speed",
        juce::NormalisableRange<float> (0.0f, 100.0f, 0.01f), 55.0f));
    p.push_back (std::make_unique<juce::AudioParameterFloat> ("amount", "Amount",
        juce::NormalisableRange<float> (0.0f, 100.0f, 0.01f), 100.0f));
    p.push_back (std::make_unique<juce::AudioParameterChoice> ("root", "Key",
        juce::StringArray { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" }, 0));
    p.push_back (std::make_unique<juce::AudioParameterChoice> ("scale", "Scale",
        juce::StringArray { "Chromatic", "Major", "Minor" }, 2));
    return { p.begin(), p.end() };
}

bool MonkTuneAudioProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto in = layouts.getMainInputChannelSet();
    const auto out = layouts.getMainOutputChannelSet();
    return in == out && (out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo());
}

void MonkTuneAudioProcessor::prepareToPlay (double sr, int)
{
    sampleRateHz = sr;
    analysis.fill (0.0f);
    for (auto& channelDelay : delay) channelDelay.fill (0.0f);
    analysisWrite = analysisCount = writeIndex = 0;
    currentMidi = 69.0;
    smoothedRatio = targetRatio = 1.0;
    phase = 0.0;
    samplesUntilAnalysis = 0;
}

float MonkTuneAudioProcessor::detectPitchHz()
{
    if (analysisCount < analysisSize) return 0.0f;

    // Difference-based autocorrelation over a voice-friendly range.
    const int minLag = juce::jmax (2, (int) (sampleRateHz / 1000.0));
    const int maxLag = juce::jmin (analysisSize / 2, (int) (sampleRateHz / 65.0));
    float best = 0.0f;
    int bestLag = 0;

    for (int lag = minLag; lag <= maxLag; ++lag)
    {
        double corr = 0.0, e1 = 0.0, e2 = 0.0;
        for (int i = 0; i < analysisSize - lag; i += 2)
        {
            const float a = analysis[(analysisWrite + i) % analysisSize];
            const float b = analysis[(analysisWrite + i + lag) % analysisSize];
            corr += (double) a * b;
            e1 += (double) a * a;
            e2 += (double) b * b;
        }
        const float score = (e1 > 1.0e-8 && e2 > 1.0e-8)
            ? (float) (corr / std::sqrt (e1 * e2)) : 0.0f;
        if (score > best) { best = score; bestLag = lag; }
    }

    if (bestLag == 0 || best < 0.55f) return 0.0f;
    return (float) (sampleRateHz / bestLag);
}

double MonkTuneAudioProcessor::getTargetMidi (double midi, int root, int scale) const
{
    if (scale == 0) return std::round (midi);
    static const int major[] = { 0, 2, 4, 5, 7, 9, 11 };
    static const int minor[] = { 0, 2, 3, 5, 7, 8, 10 };
    const int* intervals = scale == 1 ? major : minor;
    const int octave = (int) std::floor ((midi - root) / 12.0);
    double bestNote = midi;
    double bestDistance = 1000.0;
    for (int o = octave - 1; o <= octave + 1; ++o)
        for (int i = 0; i < 7; ++i)
        {
            const double note = root + o * 12 + intervals[i];
            const double distance = std::abs (midi - note);
            if (distance < bestDistance) { bestDistance = distance; bestNote = note; }
        }
    return bestNote;
}

void MonkTuneAudioProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    const int channels = buffer.getNumChannels();
    const int n = buffer.getNumSamples();
    const float speed = parameters.getRawParameterValue ("speed")->load();
    const float amount = parameters.getRawParameterValue ("amount")->load() * 0.01f;
    const auto* rootParam = dynamic_cast<const juce::AudioParameterChoice*> (parameters.getParameter ("root"));
    const auto* scaleParam = dynamic_cast<const juce::AudioParameterChoice*> (parameters.getParameter ("scale"));
    const int root = rootParam != nullptr ? rootParam->getIndex() : 0;
    const int scale = scaleParam != nullptr ? scaleParam->getIndex() : 2;

    // Analyze a mono sum; update target periodically to keep CPU use predictable.
    for (int i = 0; i < n; ++i)
    {
        float mono = 0.0f;
        for (int ch = 0; ch < channels; ++ch) mono += buffer.getReadPointer (ch)[i];
        mono /= (float) juce::jmax (1, channels);
        analysis[(size_t) analysisWrite] = mono;
        analysisWrite = (analysisWrite + 1) % analysisSize;
        analysisCount = juce::jmin (analysisCount + 1, analysisSize);

        if (++samplesUntilAnalysis >= 256 && analysisCount == analysisSize)
        {
            samplesUntilAnalysis = 0;
            const float hz = detectPitchHz();
            if (hz > 0.0f)
            {
                const double midi = 69.0 + 12.0 * std::log2 (hz / 440.0);
                currentMidi = midi;
                const double snapped = getTargetMidi (midi, root, scale);
                targetRatio = std::pow (2.0, (snapped - midi) / 12.0);
            }
        }

        // Faster speed means shorter glide. The amount control blends correction in/out.
        const double glideMs = 2.0 + (100.0 - speed) * 8.0;
        const double coeff = std::exp (-1.0 / (sampleRateHz * glideMs * 0.001));
        smoothedRatio = coeff * smoothedRatio + (1.0 - coeff) * targetRatio;

        // Two overlapping delay taps reduce the discontinuity of a moving read head.
        const double window = 0.035 * sampleRateHz;
        phase += std::abs (1.0 - smoothedRatio) / window;
        phase -= std::floor (phase);
        const double delayA = 0.012 * sampleRateHz + phase * window;
        const double delayB = 0.012 * sampleRateHz + std::fmod (phase + 0.5, 1.0) * window;
        const float fadeA = (float) (0.5 + 0.5 * std::cos (juce::MathConstants<double>::twoPi * phase));
        const float fadeB = 1.0f - fadeA;

        for (int ch = 0; ch < channels; ++ch)
        {
            auto* data = buffer.getWritePointer (ch);
            const float input = data[i];
            delay[(size_t) ch][(size_t) writeIndex] = input;
            const auto readAt = [this, ch] (double d)
            {
                double pos = (double) writeIndex - d;
                while (pos < 0.0) pos += delaySize;
                const int i0 = ((int) pos) % delaySize;
                const int i1 = (i0 + 1) % delaySize;
                const float frac = (float) (pos - std::floor (pos));
                return delay[(size_t) ch][(size_t) i0] + frac * (delay[(size_t) ch][(size_t) i1] - delay[(size_t) ch][(size_t) i0]);
            };
            const float shifted = readAt (delayA) * fadeA + readAt (delayB) * fadeB;
            data[i] = input * (1.0f - amount) + shifted * amount;
        }
        writeIndex = (writeIndex + 1) % delaySize;
    }
}

juce::AudioProcessorEditor* MonkTuneAudioProcessor::createEditor()
{
    return new MonkTuneAudioProcessorEditor (*this);
}

void MonkTuneAudioProcessor::getStateInformation (juce::MemoryBlock& dest)
{
    auto state = parameters.copyState();
    std::unique_ptr<juce::XmlElement> xml (state.createXml());
    copyXmlToBinary (*xml, dest);
}

void MonkTuneAudioProcessor::setStateInformation (const void* data, int size)
{
    std::unique_ptr<juce::XmlElement> xml (getXmlFromBinary (data, size));
    if (xml != nullptr && xml->hasTagName (parameters.state.getType()))
        parameters.replaceState (juce::ValueTree::fromXml (*xml));
}

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new MonkTuneAudioProcessor();
}
