#pragma once

#include <memory>

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_utils/juce_audio_utils.h>

#include "PanelView.h"

class ScProcessor;

// The instrument's 800x480 touchscreen, shown at its own size; the mouse is a finger.
class ScreenView : public juce::Component {
public:
    explicit ScreenView(ScProcessor& owner) : processor_(owner) {}
    void paint(juce::Graphics& g) override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    bool refresh();  // takes the instrument's newest frame; true if there was one
    static constexpr int kWidth = 800, kHeight = 480;

private:
    juce::Point<int> toScreen(const juce::MouseEvent& e) const;
    ScProcessor& processor_;
    juce::Image image_{juce::Image::ARGB, kWidth, kHeight, true};
    std::uint64_t seen_ = 0;
    int trackingId_ = 1;
};

// The whole editor is laid out in design units (the panel, a bar above it and the piano under it) and scaled to the window.
class ScEditor : public juce::AudioProcessorEditor, private juce::Timer {
public:
    explicit ScEditor(ScProcessor& owner);
    ~ScEditor() override;
    void paint(juce::Graphics& g) override;
    void resized() override;

private:
    static constexpr int kBarHeight = 30, kKeyboardHeight = 70;
    static constexpr int kDesignWidth = PanelView::kWidth, kDesignHeight = kBarHeight + PanelView::kHeight + kKeyboardHeight;
    void timerCallback() override;
    void chooseFolder();
    void showLatencyMenu();

    ScProcessor& processor_;
    juce::Component root_;
    juce::Label status_;
    juce::TextButton folder_{"folder"}, latency_{"latency"};
    std::unique_ptr<juce::FileChooser> chooser_;
    PanelView panel_;
    ScreenView screen_;
    juce::MidiKeyboardComponent keyboard_;
};
