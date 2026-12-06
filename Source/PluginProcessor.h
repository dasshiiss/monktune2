#pragma once
#include <JuceHeader.h>

class MonkTuneAudioProcessor : public juce::AudioProcessor
{
public:
    MonkTuneAudioProcessor();
    ~MonkTuneAudioProcessor() override = default;

    void prepareToPlay (double sampleRate, int samplesPerBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }
    const juce::String getName() const override { return "MonkTune"; }
    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }
    double getTailLengthSeconds() const override { return 0.1; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;

    juce::AudioProcessorValueTreeState parameters;
    static juce::AudioProcessorValueTreeState::ParameterLayout createParameterLayout();

private:
    static constexpr int analysisSize = 2048;
    static constexpr int delaySize = 8192;
    std::array<float, analysisSize> analysis {};
    int analysisWrite = 0;
    int analysisCount = 0;
    std::array<std::array<float, delaySize>, 2> delay {};
    int writeIndex = 0;
    double currentMidi = 69.0;
    double targetRatio = 1.0;
    double smoothedRatio = 1.0;
    double phase = 0.0;
    double sampleRateHz = 44100.0;
    int samplesUntilAnalysis = 0;

    float detectPitchHz();
    double getTargetMidi (double midi, int root, int scale) const;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MonkTuneAudioProcessor)
};
