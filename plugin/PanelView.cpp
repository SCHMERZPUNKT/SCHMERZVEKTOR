#include "PanelView.h"

#include <cmath>
#include <iterator>

#include "ScProcessor.h"
#include "SvArt.h"

// The artwork is our own (plugin/art): a rendered chassis and sprite sheets for the controls, drawn at twice the design size. Coordinates
// below are design units, copied from the design canvas.
namespace {
const juce::Colour kInk(0xffe6e9ef), kLedOn(0xffffc94a);
constexpr float kPixelsPerUnit = 2.2f;  // drag distance for one encoder unit (a full turn is about 85 units)

juce::Image load(const char* data, int size) { return juce::ImageCache::getFromMemory(data, size); }

// Draws cell (col, row) of a sprite sheet whose cells are cw x ch design units (the sheet has twice the pixels).
void cell(juce::Graphics& g, const juce::Image& sheet, int col, int row, int cw, int ch) {
    g.drawImage(sheet, 0, 0, cw, ch, col * cw * 2, row * ch * 2, cw * 2, ch * 2);
}

void centredLines(juce::Graphics& g, const juce::String& text, int cx, int top, int width, int lineHeight) {
    const auto lines = juce::StringArray::fromLines(text);
    for (int i = 0; i < lines.size(); ++i) g.drawText(lines[i], cx - width / 2, top + i * lineHeight, width, lineHeight, juce::Justification::centred);
}

struct KnobSpec { const char* label; int x, y; int cc; bool pointer; };
// cc: the external controller whose parameter this encoder moves on the main screen, for reading the value back (-1: none).
// The five at y = 720 drive sets of bars on the screen, so no single pointer position is right for them.
const KnobSpec kKnobs[] = {
    {"Attack", 80, 155, 13, true}, {"Decay", 213, 155, 14, true}, {"Sustain", 80, 290, 15, true}, {"Release", 213, 290, 50, true},
    {"Suborbit Size\nDetune", 213, 440, 2, true}, {"Suborbit Speed\nGlide", 213, 575, 47, true},
    {"Vibrato Speed", 80, 725, 51, true}, {"Vibrato Depth", 213, 725, 18, true}, {"Tremolo Speed", 80, 855, 19, true}, {"Tremolo Depth", 213, 855, 20, true},
    {"Overtone Gen 1\nDrive Amount", 432, 720, -1, false}, {"Overtone Gen 2\nDrive Colour", 598, 720, -1, false}, {"Overtone Blend\nReverb Size", 767, 720, -1, false},
    {"Filter Cutoff\nReverb Colour", 935, 720, -1, false}, {"Filter Resonance\nMaster Resonance", 1102, 720, -1, false},
    {"Delay Time", 432, 855, 26, true}, {"Delay Feedback", 598, 855, 27, true}, {"Chorus Speed", 767, 855, 28, true}, {"Chorus Depth", 935, 855, 29, true}, {"Chorus Colour", 1102, 855, 30, true},
    {"Reverb", 1323, 155, 10, true}, {"Master", 1455, 155, 49, true}, {"Chorus", 1323, 290, 11, true}, {"Delay", 1455, 290, 12, true}, {"Note Length", 1323, 435, 31, true}};
struct SwitchSpec { const char* label; int cc, n, x, y; };
const SwitchSpec kSwitches[] = {{"Control", 64, 3, 87, 572}, {"Feed Direction", 65, 3, 1451, 572}, {"Active", 66, 2, 1317, 570}, {"Orbiter", 67, 2, 1358, 718},
                                {"Vibrato and\nTremolo", 68, 2, 1451, 718}, {"Delay", 69, 2, 1358, 852}, {"Chorus", 70, 2, 1451, 852}};
struct ButtonSpec { const char* label; int cc, x, y; };
const ButtonSpec kButtons[] = {{"Corner Select", 71, 87, 437}, {"Feed", 72, 1453, 435}, {"Focus", 73, 1263, 718}, {"Tap", 74, 1263, 852}};
struct Led { int x, y; int cc; int on; bool blink = false; };  // lit when the instrument's echo for `cc` equals `on` (blink: flashes on each message)
const Led kLeds[] = {{128, 545, 64, 0}, {128, 572, 64, 1}, {128, 599, 64, 2}, {1492, 545, 65, 0}, {1492, 572, 65, 1}, {1492, 599, 65, 2},
                     {1358, 571, 66, 1}, {1398, 718, 67, 1}, {1492, 718, 68, 1}, {1398, 852, 69, 1}, {1492, 852, 70, 1}, {1304, 718, 73, 1}, {1304, 852, 74, 1, true}};
}  // namespace

// The chassis and the logo: static, cached.
struct PanelView::Backdrop : juce::Component {
    Backdrop() : plate(load(SvArt::plate_png, SvArt::plate_pngSize)) {
        setInterceptsMouseClicks(false, false);
        setBufferedToImage(true);
        if (auto xml = juce::XmlDocument::parse(juce::String::fromUTF8(SvArt::lockup_svg, SvArt::lockup_svgSize))) logo = juce::Drawable::createFromSVG(*xml);
    }
    void paint(juce::Graphics& g) override {
        g.setImageResamplingQuality(juce::Graphics::highResamplingQuality);
        g.drawImage(plate, 0, 30, kWidth, kHeight, 0, 0, plate.getWidth(), plate.getHeight());
        if (logo) logo->drawWithin(g, juce::Rectangle<float>(498, 62, 542, 59), juce::RectanglePlacement::centred, 1.0f);
    }
    juce::Image plate;
    std::unique_ptr<juce::Drawable> logo;
};

// Printed labels and section titles: above the controls' soft shadows so they stay readable; static, cached.
struct PanelView::Labels : juce::Component {
    Labels() { setInterceptsMouseClicks(false, false); setBufferedToImage(true); }
    void paint(juce::Graphics& g) override {
        const auto font = [](float size) { return juce::Font(juce::FontOptions("Helvetica Neue", size, juce::Font::plain)); };
        g.setColour(kInk);
        g.setFont(font(15));
        for (const auto& k : kKnobs) centredLines(g, k.label, k.x, k.y + 46, 170, 18);
        for (const auto& s : kSwitches) centredLines(g, s.label, s.x, s.y + 44, 170, 18);
        for (const auto& b : kButtons) centredLines(g, b.label, b.x, b.y + 45, 170, 18);
        g.setFont(font(12));
        struct P { const char* t; int x, y; };
        for (const auto& p : {P{"Upper", 47, 549}, P{"Auto", 45, 576}, P{"Lower", 48, 602}, P{"Arp", 1408, 550}, P{"Both", 1411, 576}, P{"Delay", 1413, 602}})
            g.drawText(p.t, p.x - 28, p.y - 8, 56, 16, juce::Justification::centred);
        // section titles with a rule on each side
        g.setFont(font(17));
        const auto section = [&](const char* t, float cx, float cy, float half) {
            juce::GlyphArrangement ga;
            ga.addLineOfText(g.getCurrentFont(), t, 0.0f, 0.0f);
            const float w = ga.getBoundingBox(0, -1, true).getWidth();
            g.setColour(kInk);
            g.drawText(t, juce::Rectangle<float>(cx - w / 2 - 4, cy - 11, w + 8, 22), juce::Justification::centred);
            g.setColour(kInk.withAlpha(0.5f));
            g.fillRect(cx - half, cy - 0.5f, half - w / 2 - 10, 1.0f);
            g.fillRect(cx + w / 2 + 10, cy - 0.5f, half - w / 2 - 10, 1.0f);
        };
        section("Envelope", 154, 103, 120); section("Mixer", 1387, 102, 120); section("Input", 87, 383, 45); section("Mod", 221, 383, 45);
        section("Arpeggiator", 1387, 383, 120); section("Sync", 1387, 662, 120);
        g.setColour(kInk.withAlpha(0.5f));
        g.fillRect(357, 808, 828, 1);
    }
};

// An encoder: dragging up or down (or the wheel) sends relative moves; the pointer shows the instrument's own value when it can be read.
struct PanelView::Knob : juce::Component {
    Knob(ScProcessor& p, int encoder, const KnobSpec& s, const juce::Image& sprites) : proc(p), enc(encoder), spec(s), sheet(sprites) {
        setBounds(s.x - 60, s.y - 52, 120, 136);
        // The sprites were rendered from one camera above (771.5, 690), so each knob has its own angle and its cap sits a little off its centre.
        const float lift = 25.5f / (2300.0f - 25.5f);
        capX = 60 + (s.x - 771.5f) * lift;
        capY = 52 + (s.y - 690.0f) * lift;
    }
    bool hitTest(int x, int y) override { return std::hypot(x - 60.0f, y - 52.0f) < 48.0f; }
    void paint(juce::Graphics& g) override {
        const float rot = -135.0f + 270.0f * juce::jlimit(0.0f, 1.0f, value);
        const int frame = static_cast<int>(std::lround(std::fmod(std::fmod(rot, 20.0f) + 20.0f, 20.0f) / (20.0f / 6.0f))) % 6;  // the knurling repeats every 20 degrees
        cell(g, sheet, frame, enc - 1, 120, 136);
        if (!spec.pointer) return;
        g.addTransform(juce::AffineTransform::rotation(juce::degreesToRadians(rot), capX, capY));
        const juce::Rectangle<float> line(capX - 1.5f, capY - 27.0f, 3.0f, 15.0f);
        g.setColour(juce::Colours::black.withAlpha(0.5f));
        g.fillRoundedRectangle(line.expanded(0.8f), 2.3f);
        g.setColour(kInk.withAlpha(0.9f));
        g.fillRoundedRectangle(line, 1.5f);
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
        value = juce::jlimit(0.0f, 1.0f, value + units * 0.01171875f);  // follow our own moves until the instrument's value is read back
        repaint();
    }
    void refresh() {
        float v;
        if (spec.cc >= 0 && proc.engine().readParam(spec.cc, v) && std::abs(v - value) > 1e-4f) { value = v; repaint(); }
    }
    ScProcessor& proc;
    int enc; const KnobSpec& spec; const juce::Image& sheet;
    float value = 0.5f, carry = 0, capX = 60, capY = 52;
    int sent = 0;
};

// A toggle with two or three positions. The state comes back from the instrument as an echo on the same controller.
struct PanelView::Switch : juce::Component {
    Switch(ScProcessor& p, int row, const SwitchSpec& s, const juce::Image& sprites) : proc(p), index(row), cc(s.cc), n(s.n), sheet(sprites) { setBounds(s.x - 36, s.y - 40, 72, 96); }
    void paint(juce::Graphics& g) override {
        // columns: up, middle, down; a two-position switch uses up and down. Before the first echo: middle / down.
        const int col = n == 3 ? (state < 0 ? 1 : state) : (state == 1 ? 0 : 2);
        cell(g, sheet, col, index, 72, 96);
    }
    // A flick or drag steps the lever one position per 14 px; a click without a drag jumps to the clicked third (or half).
    void mouseDown(const juce::MouseEvent&) override { startPos = state >= 0 ? state : (n == 3 ? 1 : 0); }
    void mouseDrag(const juce::MouseEvent& e) override {
        const int steps = static_cast<int>(std::lround(-e.getDistanceFromDragStartY() / 14.0f));  // up is positive
        set(n == 3 ? juce::jlimit(0, 2, startPos - steps) : (steps > 0 ? 1 : steps < 0 ? 0 : startPos));
    }
    void mouseUp(const juce::MouseEvent& e) override {
        if (e.getDistanceFromDragStart() > 4) return;
        set(n == 3 ? juce::jlimit(0, 2, static_cast<int>(e.y * 3.0f / getHeight())) : (e.y < getHeight() / 2 ? 1 : 0));
    }
    void set(int pos) { if (pos == state) return; state = pos; proc.engine().panelSwitch(cc, pos); repaint(); }
    void refresh() { const int s = proc.engine().panelLed(cc); if (s >= 0 && s != state) { state = s; repaint(); } }
    ScProcessor& proc; int index, cc, n, state = -1, startPos = 0; const juce::Image& sheet;
};

struct PanelView::Button : juce::Component {
    Button(ScProcessor& p, int row, const ButtonSpec& s, const juce::Image& sprites) : proc(p), index(row), cc(s.cc), sheet(sprites) { setBounds(s.x - 40, s.y - 40, 80, 80); }
    void paint(juce::Graphics& g) override { cell(g, sheet, down ? 1 : 0, index, 80, 80); }
    void mouseDown(const juce::MouseEvent&) override { down = true; proc.engine().panelSwitch(cc, 1); repaint(); }
    void mouseUp(const juce::MouseEvent&) override { down = false; proc.engine().panelSwitch(cc, 0); repaint(); }
    ScProcessor& proc; int index, cc; bool down = false; const juce::Image& sheet;
};

// All the LEDs and the light a lit one spills on the panel; only the one that changed is repainted.
struct PanelView::LedLayer : juce::Component {
    LedLayer(ScProcessor& p, const juce::Image& sprites) : proc(p), sheet(sprites) { setInterceptsMouseClicks(false, false); }
    bool lit(size_t i, std::uint32_t now) const {
        const auto& l = kLeds[i];
        return l.blink ? now < flashUntil[i] : proc.engine().panelLed(l.cc) == l.on;
    }
    void paint(juce::Graphics& g) override {
        const auto now = juce::Time::getMillisecondCounter();
        for (size_t i = 0; i < std::size(kLeds); ++i) {
            const auto& l = kLeds[i];
            const bool on = lit(i, now);
            if (on) {
                const juce::Point<float> c(static_cast<float>(l.x), static_cast<float>(l.y));
                g.setGradientFill(juce::ColourGradient(kLedOn.withAlpha(0.5f), c, kLedOn.withAlpha(0.0f), c.translated(30.8f, 0), true));
                g.fillEllipse(c.x - 32, c.y - 32, 64, 64);
            }
            const juce::Graphics::ScopedSaveState save(g);
            g.setOrigin(l.x - 13, l.y - 13);
            cell(g, sheet, on ? 1 : 0, static_cast<int>(i), 26, 26);
        }
    }
    void refresh() {
        const auto now = juce::Time::getMillisecondCounter();
        for (size_t i = 0; i < std::size(kLeds); ++i) {
            if (kLeds[i].blink) {
                const auto n = proc.engine().panelLedCount(kLeds[i].cc);
                if (n != counts[i]) { counts[i] = n; flashUntil[i] = now + 120; }
            }
            const bool on = lit(i, now);
            if (on != shown[i]) { shown[i] = on; repaint(kLeds[i].x - 32, kLeds[i].y - 32, 64, 64); }
        }
    }
    ScProcessor& proc; const juce::Image& sheet;
    std::array<std::uint32_t, std::size(kLeds)> counts{}, flashUntil{};
    std::array<bool, std::size(kLeds)> shown{};
};

PanelView::PanelView(ScProcessor& owner)
    : processor_(owner), knobs_(load(SvArt::knobs_png, SvArt::knobs_pngSize)), switches_(load(SvArt::switches_png, SvArt::switches_pngSize)),
      buttons_(load(SvArt::buttons_png, SvArt::buttons_pngSize)), leds_(load(SvArt::leds_png, SvArt::leds_pngSize)) {
    const auto add = [this](std::unique_ptr<juce::Component> c) { addAndMakeVisible(*c); controls_.push_back(std::move(c)); };
    add(std::make_unique<Backdrop>());
    int enc = 1;
    for (const auto& k : kKnobs) { add(std::make_unique<Knob>(processor_, enc, k, knobs_)); ++enc; }
    int row = 0;
    for (const auto& s : kSwitches) add(std::make_unique<Switch>(processor_, row++, s, switches_));
    row = 0;
    for (const auto& b : kButtons) add(std::make_unique<Button>(processor_, row++, b, buttons_));
    add(std::make_unique<LedLayer>(processor_, leds_));
    add(std::make_unique<Labels>());
    for (auto& c : controls_) if (dynamic_cast<Knob*>(c.get()) == nullptr && dynamic_cast<Switch*>(c.get()) == nullptr && dynamic_cast<Button*>(c.get()) == nullptr) c->setBounds(0, 0, kWidth, kHeight + 30);
    setSize(kWidth, kHeight + 30);
}

PanelView::~PanelView() = default;

void PanelView::refresh() {
    for (auto& c : controls_) {
        if (auto* k = dynamic_cast<Knob*>(c.get())) k->refresh();
        else if (auto* s = dynamic_cast<Switch*>(c.get())) s->refresh();
        else if (auto* l = dynamic_cast<LedLayer*>(c.get())) l->refresh();
    }
}
