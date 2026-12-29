#pragma once

#include <array>
#include <memory>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

class ScProcessor;

// The instrument's front panel, laid out like the hardware and drawn here: encoders, switches, buttons and LEDs. Coordinates
// are in design units (the panel is kWidth x kHeight); the editor scales the whole thing. What each control sends and what the
// LEDs mean is in docs/findings-front-panel.md.
class PanelView : public juce::Component {
public:
    static constexpr int kWidth = 1543, kHeight = 940;
    explicit PanelView(ScProcessor& owner);
    ~PanelView() override;
    void refresh();  // pulls LED states and knob values from the instrument; repaints what changed
    juce::Rectangle<int> screenArea() const { return {369, 162, 800, 480}; }  // where the editor puts the touchscreen (panel coordinates)

private:
    struct Backdrop; struct Labels; struct Knob; struct Switch; struct Button; struct LedLayer;
    ScProcessor& processor_;
    juce::Image knobs_, switches_, buttons_, leds_;  // sprite sheets, shared by the controls
    std::vector<std::unique_ptr<juce::Component>> controls_;
};
