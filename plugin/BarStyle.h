#pragma once

#include <functional>

#include <juce_gui_basics/juce_gui_basics.h>

// The look of the top bar: near-black bar, small black pills with spaced capitals, dim status text. (The same look as the other
// SCHMERZPUNKT plugin.)
namespace bar {

inline const juce::Colour kPillFill(0xff0c0c0e), kInk(0xfff1f2f4), kSoft(0xffc9cbd0), kDim(0xff9a9ca3), kFaint(0xff8d8f96), kOrange(0xfff08a24);

// weight: 0 regular, 2 bold (the system font has no medium). spacing: letter spacing in em.
inline juce::FontOptions font(float size, int weight = 0, float spacing = 0.0f) {
    juce::FontOptions f("Helvetica Neue", size, weight >= 2 ? juce::Font::bold : juce::Font::plain);
    return spacing != 0.0f ? f.withKerningFactor(spacing) : f;
}

inline float textWidth(const juce::FontOptions& options, const juce::String& text) {
    juce::GlyphArrangement glyphs;
    glyphs.addLineOfText(juce::Font(options), text, 0, 0);
    return glyphs.getBoundingBox(0, -1, true).getWidth();
}

inline void pill(juce::Graphics& g, juce::Rectangle<float> r, float radius, juce::Colour fill = kPillFill, float edge = 0.09f) {
    g.setColour(fill);
    g.fillRoundedRectangle(r, radius);
    g.setColour(juce::Colours::white.withAlpha(edge));
    g.drawRoundedRectangle(r.reduced(0.5f), radius, 1.0f);
}

inline void chevron(juce::Graphics& g, juce::Point<float> centre, juce::Colour colour) {
    juce::Path p;
    p.startNewSubPath(centre.x - 3.5f, centre.y - 1.5f);
    p.lineTo(centre.x, centre.y + 2.0f);
    p.lineTo(centre.x + 3.5f, centre.y - 1.5f);
    g.setColour(colour);
    g.strokePath(p, juce::PathStrokeType(1.5f));
}

// A button that draws itself with a callback: (graphics, bounds, mouse over, mouse down, toggled on).
class Button : public juce::Button {
public:
    explicit Button(const juce::String& name) : juce::Button(name) {}
    std::function<void(juce::Graphics&, juce::Rectangle<float>, bool, bool, bool)> draw;
    void paintButton(juce::Graphics& g, bool over, bool down) override {
        if (draw) draw(g, getLocalBounds().toFloat(), over, down, getToggleState());
    }
};

inline void drawPillButton(juce::Graphics& g, juce::Rectangle<float> r, const juce::String& text, const juce::FontOptions& options, bool over, bool on,
                           juce::Justification justification = juce::Justification::centred, float textInset = 0) {
    pill(g, r, 7, on ? juce::Colour(0xff2c2d32) : over ? juce::Colour(0xff1c1d20) : kPillFill, on ? 0.16f : 0.09f);
    g.setColour(on ? kInk : kSoft);
    g.setFont(juce::Font(options));
    g.drawText(text, r.withTrimmedLeft(textInset), justification);
}

}  // namespace bar
