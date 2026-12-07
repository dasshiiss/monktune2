#include "PluginEditor.h"

namespace
{
    const juce::Colour bg (0xff08090d), panel (0xff11131a), purple (0xffa66cff), cyan (0xff64dfff);
    class MonkLook final : public juce::LookAndFeel_V4
    {
    public:
        MonkLook()
        {
            setColour (juce::Slider::rotarySliderFillColourId, purple);
            setColour (juce::Slider::rotarySliderOutlineColourId, juce::Colour (0xff343440));
            setColour (juce::Slider::thumbColourId, juce::Colours::white);
            setColour (juce::ComboBox::backgroundColourId, juce::Colour (0xff171923));
            setColour (juce::ComboBox::textColourId, juce::Colours::white);
            setColour (juce::ComboBox::outlineColourId, juce::Colour (0xff343440));
        }
        void drawRotarySlider (juce::Graphics& g, int x, int y, int w, int h,
            float pos, float start, float end, juce::Slider&) override
        {
            auto r = juce::Rectangle<float> ((float)x + 5, (float)y + 5, (float)w - 10, (float)h - 10);
            auto c = r.getCentre();
            const float radius = juce::jmin (r.getWidth(), r.getHeight()) * 0.5f;
            g.setColour (juce::Colour (0xff050609)); g.fillEllipse (r);
            g.setColour (juce::Colour (0xff292b36)); g.drawEllipse (r, 2.0f);
            g.setColour (juce::Colour (0xff3b3d4b)); g.drawEllipse (r.reduced (5), 1.0f);
            juce::Path arc;
            arc.addCentredArc (c.x, c.y, radius - 7, radius - 7, 0.0f, start, start + pos * (end - start), true);
            g.setColour (purple); g.strokePath (arc, juce::PathStrokeType (4.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            const float a = start + pos * (end - start);
            juce::Point<float> p (c.x + std::cos (a) * (radius - 15), c.y + std::sin (a) * (radius - 15));
            g.setColour (cyan); g.fillEllipse (juce::Rectangle<float> (7, 7).withCentre (p));
            g.setColour (juce::Colours::white.withAlpha (0.9f));
            g.setFont (juce::Font (15.0f, juce::Font::bold));
            g.drawText (juce::String ((int) std::round (pos * 100.0f)), r.toNearestInt().withSizeKeepingCentre (r.getWidth(), 24), juce::Justification::centred);
        }
    };
    MonkLook look;
}

MonkTuneAudioProcessorEditor::MonkTuneAudioProcessorEditor (MonkTuneAudioProcessor& p)
    : AudioProcessorEditor (&p), audioProcessor (p)
{
    setLookAndFeel (&look);
    setSize (760, 510);

    auto setup = [] (juce::Slider& s)
    {
        s.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
        s.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        s.setRange (0.0, 100.0, 0.01);
        s.setDoubleClickReturnValue (true, 50.0);
        s.setMouseDragSensitivity (180);
    };
    setup (speed); setup (amount);
    addAndMakeVisible (speed); addAndMakeVisible (amount);

    speedLabel.setText ("SPEED", juce::dontSendNotification);
    amountLabel.setText ("AMOUNT", juce::dontSendNotification);
    title.setText ("MonkTune", juce::dontSendNotification);
    for (auto* l : { &speedLabel, &amountLabel, &title })
    {
        l->setColour (juce::Label::textColourId, juce::Colours::white);
        l->setJustificationType (juce::Justification::centred);
        addAndMakeVisible (*l);
    }
    title.setFont (juce::Font (25.0f, juce::Font::bold));

    key.addItemList ({ "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" }, 1);
    scale.addItemList ({ "Chromatic", "Major", "Minor" }, 1);
    addAndMakeVisible (key); addAndMakeVisible (scale);
    speedAttach = std::make_unique<SliderAttachment> (p.parameters, "speed", speed);
    amountAttach = std::make_unique<SliderAttachment> (p.parameters, "amount", amount);
    keyAttach = std::make_unique<ComboAttachment> (p.parameters, "root", key);
    scaleAttach = std::make_unique<ComboAttachment> (p.parameters, "scale", scale);
}

void MonkTuneAudioProcessorEditor::paint (juce::Graphics& g)
{
    g.fillAll (bg);
    auto bounds = getLocalBounds().toFloat();
    g.setColour (panel); g.fillRoundedRectangle (bounds.reduced (10), 18.0f);
    g.setColour (juce::Colour (0xff292b38)); g.drawRoundedRectangle (bounds.reduced (10), 18.0f, 1.0f);

    // Large spectral-style center orb inspired by the reference layout.
    auto orb = juce::Rectangle<float> (80, 85, 300, 260);
    auto c = orb.getCentre();
    for (int i = 0; i < 5; ++i)
    {
        g.setColour (purple.withAlpha (0.10f + i * 0.025f));
        g.drawEllipse (orb.reduced ((float)i * 13.0f), 2.0f);
    }
    juce::ColourGradient glow (cyan.withAlpha (0.28f), c.x - 45, c.y - 35,
                               purple.withAlpha (0.03f), c.x + 70, c.y + 70, true);
    g.setGradientFill (glow);
    g.fillEllipse (orb.reduced (55));
    g.setColour (juce::Colours::white.withAlpha (0.85f));
    g.drawEllipse (orb.reduced (55), 1.5f);
    g.setColour (purple.withAlpha (0.9f));
    g.drawLine (c.x - 30, c.y + 18, c.x + 25, c.y - 28, 3.0f);
    g.setColour (cyan.withAlpha (0.9f));
    g.drawLine (c.x - 20, c.y + 25, c.x + 35, c.y + 5, 2.0f);

    g.setColour (juce::Colour (0xff292b38));
    g.drawLine (28, 380, 732, 380, 1.0f);
    g.setColour (juce::Colour (0xff8f91a3));
    g.setFont (12.0f);
    g.drawText ("MONOPHONIC PITCH CORRECTION", 28, 468, 300, 18, juce::Justification::left);
    g.drawText ("KEY / SCALE", 430, 405, 120, 18, juce::Justification::left);
}

void MonkTuneAudioProcessorEditor::resized()
{
    title.setBounds (25, 18, 260, 40);
    speed.setBounds (445, 72, 125, 125);
    speedLabel.setBounds (445, 192, 125, 22);
    amount.setBounds (590, 195, 125, 125);
    amountLabel.setBounds (590, 315, 125, 22);
    key.setBounds (430, 430, 120, 28);
    scale.setBounds (565, 430, 150, 28);
}

MonkTuneAudioProcessorEditor::~MonkTuneAudioProcessorEditor()
{
    setLookAndFeel (nullptr);
}
