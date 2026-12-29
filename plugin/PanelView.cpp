#include "PanelView.h"

#include <cmath>

#include "ScProcessor.h"

namespace {
// Panel coordinates: x - 190, y - 65 relative to a 1920x1080 picture of the hardware that was used only as a layout reference.
constexpr int ox = -190, oy = -65;
const juce::Colour kPanel(0xff2a3a5c), kPanelDark(0xff1e2b47), kInk(0xffd9deea), kKnob(0xff17181c), kKnobRim(0xff3a3d46), kLedOff(0xff4a4630), kLedOn(0xffffc94a);

// An encoder: dragging up or down (or the wheel) sends relative moves; the ring shows the instrument's own value when it can be read.
// `controller` is the external controller number whose parameter this encoder moves on the main screen (-1: not readable).
constexpr float kPixelsPerUnit = 2.2f;  // drag distance for one encoder unit (a full turn is about 85 units)
}  // namespace

struct PanelView::Knob : juce::Component {
    Knob(ScProcessor& p, int encoder, juce::String text, int readCc) : proc(p), enc(encoder), label(std::move(text)), cc(readCc) { setRepaintsOnMouseActivity(true); }
    void paint(juce::Graphics& g) override {
        const auto b = getLocalBounds().toFloat().reduced(2.0f);
        const auto c = b.getCentre();
        const float r = b.getWidth() * 0.5f;
        g.setColour(juce::Colours::black.withAlpha(0.45f));
        g.fillEllipse(c.x - r + 2, c.y - r + 4, 2 * r, 2 * r);
        g.setGradientFill(juce::ColourGradient(kKnobRim, c.x, c.y - r, kKnob, c.x, c.y + r, false));
        g.fillEllipse(c.x - r, c.y - r, 2 * r, 2 * r);
        g.setColour(kKnob);
        g.fillEllipse(c.x - r * 0.82f, c.y - r * 0.82f, r * 1.64f, r * 1.64f);
        const float a0 = juce::MathConstants<float>::pi * 0.75f, a1 = juce::MathConstants<float>::pi * 2.25f;  // lower left, over the top, to lower right
        const float angle = a0 + (a1 - a0) * juce::jlimit(0.0f, 1.0f, value);
        g.setColour(isMouseOverOrDragging() ? juce::Colours::white : kInk);
        g.drawLine(c.x, c.y, c.x + std::cos(angle) * r * 0.78f, c.y + std::sin(angle) * r * 0.78f, 3.0f);
    }
    void mouseDown(const juce::MouseEvent&) override { carry = 0; sent = 0; }
    void mouseDrag(const juce::MouseEvent& e) override {
        const float units = -e.getDistanceFromDragStartY() / (e.mods.isShiftDown() ? kPixelsPerUnit * 4 : kPixelsPerUnit);
        const int whole = static_cast<int>(units) - sent;
        if (whole != 0) { move(whole); sent += whole; }
    }
    void mouseWheelMove(const juce::MouseEvent&, const juce::MouseWheelDetails& w) override {
        carry += w.deltaY * 6.0f;
        const int whole = static_cast<int>(carry);
        if (whole != 0) { carry -= whole; move(whole); }
    }
    void move(int units) {
        proc.engine().panelEncoder(enc, units);
        if (cc < 0) value = juce::jlimit(0.0f, 1.0f, value + units * 0.01171875f);  // no readback: follow our own moves
    }
    void refresh() {
        float v;
        if (cc >= 0 && proc.engine().readParam(cc, v) && std::abs(v - value) > 1e-4f) { value = v; repaint(); }
        else if (cc < 0) repaint();
    }
    ScProcessor& proc;
    int enc; juce::String label; int cc;
    float value = 0.5f, carry = 0;
    int sent = 0;
};

// A toggle with two or three positions and its LEDs. The state comes back from the instrument as an echo on the same controller.
struct PanelView::Switch : juce::Component {
    Switch(ScProcessor& p, int controller, int positions) : proc(p), cc(controller), n(positions) {}
    void paint(juce::Graphics& g) override {
        const auto b = getLocalBounds().toFloat();
        g.setColour(kKnob);
        g.fillRoundedRectangle(b.reduced(b.getWidth() * 0.3f, 2.0f), 6.0f);
        const float y = n == 3 ? b.getHeight() * (0.2f + 0.3f * std::max(0, state)) : b.getHeight() * (state == 1 ? 0.25f : 0.75f);
        g.setColour(state < 0 ? kKnobRim : kInk);
        g.fillEllipse(b.getCentreX() - 11, y - 11, 22, 22);
    }
    void mouseDown(const juce::MouseEvent& e) override {
        const int pos = n == 3 ? juce::jlimit(0, 2, static_cast<int>(e.y * 3.0f / getHeight())) : (e.y < getHeight() / 2 ? 1 : 0);
        state = pos;
        proc.engine().panelSwitch(cc, pos);
        repaint();
    }
    void refresh() { const int s = proc.engine().panelLed(cc); if (s >= 0 && s != state) { state = s; repaint(); } }
    ScProcessor& proc; int cc, n, state = -1;
};

struct PanelView::Button : juce::Component {
    Button(ScProcessor& p, int controller) : proc(p), cc(controller) {}
    void paint(juce::Graphics& g) override {
        const auto b = getLocalBounds().toFloat().reduced(3.0f);
        g.setColour(kKnobRim); g.fillRoundedRectangle(b, 7.0f);
        g.setColour(down ? kKnobRim.brighter(0.2f) : kKnob); g.fillRoundedRectangle(b.reduced(4.0f), 5.0f);
    }
    void mouseDown(const juce::MouseEvent&) override { down = true; proc.engine().panelSwitch(cc, 1); repaint(); }
    void mouseUp(const juce::MouseEvent&) override { down = false; proc.engine().panelSwitch(cc, 0); repaint(); }
    ScProcessor& proc; int cc; bool down = false;
};

namespace {
struct Led { int x, y; int cc; int on; bool blink = false; };  // lit when the instrument's echo for `cc` equals `on` (blink: flashes on each message)
}

struct LedLayer : juce::Component {
    LedLayer(ScProcessor& p, std::vector<Led> l) : proc(p), leds(std::move(l)), counts(leds.size(), 0), flashUntil(leds.size(), 0) { setInterceptsMouseClicks(false, false); }
    void paint(juce::Graphics& g) override {
        const auto now = juce::Time::getMillisecondCounter();
        for (size_t i = 0; i < leds.size(); ++i) {
            const auto& l = leds[i];
            const bool lit = l.blink ? now < flashUntil[i] : proc.engine().panelLed(l.cc) == l.on;
            g.setColour(lit ? kLedOn : kLedOff);
            g.fillEllipse(static_cast<float>(l.x - 7), static_cast<float>(l.y - 7), 14.0f, 14.0f);
            g.setColour(juce::Colours::black.withAlpha(0.5f));
            g.drawEllipse(static_cast<float>(l.x - 7), static_cast<float>(l.y - 7), 14.0f, 14.0f, 1.5f);
        }
    }
    void refresh() {
        const auto now = juce::Time::getMillisecondCounter();
        bool changed = false;
        for (size_t i = 0; i < leds.size(); ++i) {
            if (leds[i].blink) {
                const auto n = proc.engine().panelLedCount(leds[i].cc);
                if (n != counts[i]) { counts[i] = n; flashUntil[i] = now + 120; changed = true; }
                else if (flashUntil[i] && now >= flashUntil[i]) { flashUntil[i] = 0; changed = true; }
            }
            const int s = proc.engine().panelLed(leds[i].cc);
            if (s != last[leds[i].cc & 127]) { last[leds[i].cc & 127] = s; changed = true; }
        }
        if (changed) repaint();
    }
    ScProcessor& proc; std::vector<Led> leds; std::vector<std::uint32_t> counts, flashUntil; std::array<int, 128> last{};
};

PanelView::PanelView(ScProcessor& owner) : processor_(owner) {
    struct K { int enc; const char* label; int x, y; int cc; };
    // cc: the external controller whose parameter this encoder moves on the main screen, for reading the value back (-1: none)
    static const K knobs[] = {
        {1, "Attack", 270, 190, 13}, {2, "Decay", 403, 190, 14}, {3, "Sustain", 270, 325, 15}, {4, "Release", 403, 325, 50},
        {5, "Suborbit Size\nDetune", 403, 475, -1}, {6, "Suborbit Speed\nGlide", 403, 610, -1},
        {7, "Vibrato Speed", 270, 760, 51}, {8, "Vibrato Depth", 403, 760, 18}, {9, "Tremolo Speed", 270, 890, 19}, {10, "Tremolo Depth", 403, 890, 20},
        {11, "Overtone Gen 1\nDrive Amount", 622, 755, -1}, {12, "Overtone Gen 2\nDrive Colour", 788, 755, -1}, {13, "Overtone Blend\nReverb Size", 957, 755, -1},
        {14, "Filter Cutoff\nReverb Colour", 1125, 755, -1}, {15, "Filter Resonance\nMaster Resonance", 1292, 755, -1},
        {16, "Delay Time", 622, 890, 26}, {17, "Delay Feedback", 788, 890, 27}, {18, "Chorus Speed", 957, 890, 28}, {19, "Chorus Depth", 1125, 890, 29}, {20, "Chorus Colour", 1292, 890, 30},
        {21, "Reverb", 1513, 190, 10}, {22, "Master", 1645, 190, 49}, {23, "Chorus", 1513, 325, 11}, {24, "Delay", 1645, 325, 12}, {25, "Note Length", 1513, 470, 31}};
    for (const auto& k : knobs) {
        auto knob = std::make_unique<Knob>(processor_, k.enc, k.label, k.cc);
        knob->setBounds(k.x + ox - 40, k.y + oy + 30 - 40, 80, 80);
        addAndMakeVisible(*knob);
        controls_.push_back(std::move(knob));
    }
    struct S { int cc, n; int x, y; };
    static const S switches[] = {{64, 3, 277, 607}, {65, 3, 1641, 607}, {66, 2, 1507, 605}, {67, 2, 1548, 753}, {68, 2, 1641, 753}, {69, 2, 1548, 887}, {70, 2, 1641, 887}};
    for (const auto& s : switches) {
        auto sw = std::make_unique<Switch>(processor_, s.cc, s.n);
        sw->setBounds(s.x + ox - 24, s.y + oy + 30 - 40, 48, 80);
        addAndMakeVisible(*sw);
        controls_.push_back(std::move(sw));
    }
    struct B { int cc, x, y; };
    static const B buttons[] = {{71, 277, 472}, {72, 1643, 470}, {73, 1453, 753}, {74, 1453, 887}};
    for (const auto& b : buttons) {
        auto bt = std::make_unique<Button>(processor_, b.cc);
        bt->setBounds(b.x + ox - 36, b.y + oy + 30 - 36, 72, 72);
        addAndMakeVisible(*bt);
        controls_.push_back(std::move(bt));
    }
    std::vector<Led> leds = {{318, 580, 64, 0}, {318, 607, 64, 1}, {318, 634, 64, 2}, {1682, 580, 65, 0}, {1682, 607, 65, 1}, {1682, 634, 65, 2},
                             {1548, 606, 66, 1}, {1588, 753, 67, 1}, {1682, 753, 68, 1}, {1588, 887, 69, 1}, {1682, 887, 70, 1},
                             {1494, 753, 73, 1}, {1494, 887, 74, 1, true}};
    for (auto& l : leds) { l.x += ox; l.y += oy + 30; }
    auto layer = std::make_unique<LedLayer>(processor_, std::move(leds));
    layer->setBounds(0, 0, kWidth, kHeight + 30);
    addAndMakeVisible(*layer);
    controls_.push_back(std::move(layer));
    setSize(kWidth, kHeight + 30);
}

PanelView::~PanelView() = default;

void PanelView::paint(juce::Graphics& g) {
    const auto area = getLocalBounds().withTrimmedTop(30).toFloat();
    g.setGradientFill(juce::ColourGradient(kPanel.brighter(0.08f), 0, 30, kPanelDark, 0, static_cast<float>(kHeight + 30), false));
    g.fillRoundedRectangle(area, 10.0f);
    g.setColour(juce::Colours::black.withAlpha(0.6f));
    g.drawRoundedRectangle(area.reduced(1.0f), 10.0f, 2.0f);
    // the screen's bezel
    g.setColour(juce::Colours::black);
    g.fillRoundedRectangle(juce::Rectangle<float>(525 + ox, 187 + oy + 30, 868, 501), 8.0f);
    g.setColour(kInk);
    g.setFont(juce::FontOptions(15.0f));
    const auto label = [&](float x, float y, const juce::String& text, float w = 190.0f) {
        g.drawFittedText(text, juce::Rectangle<int>(static_cast<int>(x + ox - w / 2), static_cast<int>(y + oy + 30 - 14), static_cast<int>(w), 36), juce::Justification::centredTop, 2);
    };
    struct L { const char* t; int x, y; };
    static const L labels[] = {
        {"Attack", 278, 252}, {"Decay", 411, 252}, {"Sustain", 278, 385}, {"Release", 410, 385}, {"Suborbit Size\nDetune", 411, 535}, {"Suborbit Speed\nGlide", 411, 668},
        {"Vibrato Speed", 279, 809}, {"Vibrato Depth", 411, 809}, {"Tremolo Speed", 279, 941}, {"Tremolo Depth", 411, 941},
        {"Overtone Gen 1\nDrive Amount", 629, 815}, {"Overtone Gen 2\nDrive Colour", 794, 815}, {"Overtone Blend\nReverb Size", 960, 815}, {"Filter Cutoff\nReverb Colour", 1127, 815},
        {"Filter Resonance\nMaster Resonance", 1292, 815}, {"Delay Time", 629, 942}, {"Delay Feedback", 794, 942}, {"Chorus Speed", 960, 942}, {"Chorus Depth", 1126, 942}, {"Chorus Colour", 1292, 942},
        {"Reverb", 1511, 252}, {"Master", 1645, 252}, {"Chorus", 1511, 385}, {"Delay", 1645, 385}, {"Note Length", 1511, 533}, {"Feed", 1644, 533},
        {"Corner Select", 278, 531}, {"Control", 279, 664}, {"Active", 1511, 665}, {"Feed Direction", 1644, 665},
        {"Focus", 1455, 811}, {"Orbiter", 1549, 811}, {"Vibrato and\nTremolo", 1642, 811}, {"Tap", 1455, 943}, {"Delay", 1549, 943}, {"Chorus", 1642, 943}};
    for (const auto& l : labels) label(static_cast<float>(l.x), static_cast<float>(l.y), l.t, 170.0f);
    g.setFont(juce::FontOptions(12.0f));
    for (const auto& l : std::initializer_list<L>{{"Upper", 237, 584}, {"Auto", 235, 611}, {"Lower", 238, 637}, {"Arp", 1598, 585}, {"Both", 1601, 611}, {"Delay", 1603, 637}})
        g.drawText(l.t, juce::Rectangle<int>(l.x + ox - 28, l.y + oy + 30 - 8, 56, 16), juce::Justification::centred);
    // section titles with a rule on each side
    g.setFont(juce::FontOptions(17.0f));
    const auto section = [&](const char* t, float cx, float y, float half) {
        const float yy = y + oy + 30, x = cx + ox, w = [&] { juce::GlyphArrangement ga; ga.addLineOfText(g.getCurrentFont(), t, 0.0f, 0.0f); return ga.getBoundingBox(0, -1, true).getWidth(); }();
        g.drawText(t, juce::Rectangle<float>(x - w / 2 - 4, yy - 11, w + 8, 22), juce::Justification::centred);
        g.setColour(kInk.withAlpha(0.5f));
        g.drawLine(x - half, yy, x - w / 2 - 10, yy, 1.0f);
        g.drawLine(x + w / 2 + 10, yy, x + half, yy, 1.0f);
        g.setColour(kInk);
    };
    section("Envelope", 344, 138, 120); section("Mixer", 1577, 137, 120); section("Input", 277, 418, 45); section("Mod", 411, 418, 45);
    section("Arpeggiator", 1577, 418, 120); section("Sync", 1577, 697, 120);
    g.setColour(kInk.withAlpha(0.5f));
    g.drawLine(547 + ox, 843 + oy + 30, 1375 + ox, 843 + oy + 30, 1.0f);
}

void PanelView::refresh() {
    for (auto& c : controls_) {
        if (auto* k = dynamic_cast<Knob*>(c.get())) k->refresh();
        else if (auto* s = dynamic_cast<Switch*>(c.get())) s->refresh();
        else if (auto* l = dynamic_cast<LedLayer*>(c.get())) l->refresh();
    }
}
