#pragma once
#include <JuceHeader.h>
#include "PluginProcessor.h"

class MonkTuneAudioProcessorEditor : public juce::AudioProcessorEditor
{
public:
    explicit MonkTuneAudioProcessorEditor (MonkTuneAudioProcessor&);
    ~MonkTuneAudioProcessorEditor() override = default;
    void paint (juce::Graphics&) override;
    void resized() override;

private:
    MonkTuneAudioProcessor& audioProcessor;
    juce::Slider speed, amount;
    juce::ComboBox key, scale;
    juce::Label speedLabel, amountLabel, title;
    using SliderAttachment = juce::AudioProcessorValueTreeState::SliderAttachment;
    using ComboAttachment = juce::AudioProcessorValueTreeState::ComboBoxAttachment;
    std::unique_ptr<SliderAttachment> speedAttach, amountAttach;
    std::unique_ptr<ComboAttachment> keyAttach, scaleAttach;
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MonkTuneAudioProcessorEditor)
};
