#include "ScEditor.h"

#include "BuildInfo.h"

#include "ScProcessor.h"
#include "SvArt.h"

void ScreenView::paint(juce::Graphics& g) {
    g.fillAll(juce::Colours::black);
    g.setImageResamplingQuality(juce::Graphics::lowResamplingQuality);
    g.drawImageAt(image_, 0, 0);
}

bool ScreenView::refresh() {
    std::vector<std::uint32_t> pixels;
    int w = 0, h = 0;
    if (!processor_.engine().frame(pixels, w, h, seen_) || w != kWidth || h != kHeight) return false;
    juce::Image::BitmapData data(image_, juce::Image::BitmapData::writeOnly);
    for (int y = 0; y < kHeight; ++y) {
        auto* row = reinterpret_cast<std::uint32_t*>(data.getLinePointer(y));
        for (int x = 0; x < kWidth; ++x) row[x] = pixels[static_cast<std::size_t>(y) * kWidth + x] | 0xff000000u;  // opaque
    }
    repaint();
    return true;
}

juce::Point<int> ScreenView::toScreen(const juce::MouseEvent& e) const {
    return {juce::jlimit(0, kWidth - 1, e.x), juce::jlimit(0, kHeight - 1, e.y)};
}

void ScreenView::mouseDown(const juce::MouseEvent& e) {
    const auto p = toScreen(e);
    downInCorner_ = p.x >= 700 && p.y >= 425;  // same corner the engine drops
    processor_.engine().touchDown(0, trackingId_++, p.x, p.y);
}
void ScreenView::mouseDrag(const juce::MouseEvent& e) {
    const auto p = toScreen(e);
    processor_.engine().touchMove(0, p.x, p.y);
}
void ScreenView::mouseUp(const juce::MouseEvent& e) {
    processor_.engine().touchUp(0);
    const auto p = toScreen(e);
    if (downInCorner_ && p.x >= 700 && p.y >= 425 && onPresetCorner) onPresetCorner();
    downInCorner_ = false;
}

PianoView::PianoView(juce::MidiKeyboardState& state)
    : art_(juce::ImageCache::getFromMemory(SvArt::keys_png, SvArt::keys_pngSize)), keys_(state, juce::MidiKeyboardComponent::horizontalKeyboard) {
    keys_.setColour(juce::MidiKeyboardComponent::whiteNoteColourId, juce::Colours::transparentBlack);
    keys_.setColour(juce::MidiKeyboardComponent::shadowColourId, juce::Colours::transparentBlack);
    keys_.setColour(juce::MidiKeyboardComponent::keySeparatorLineColourId, juce::Colours::transparentBlack);
    keys_.setScrollButtonsVisible(false);
    keys_.setKeyPressBaseOctave(4);
    addAndMakeVisible(keys_);
}

void PianoView::paint(juce::Graphics& g) {
    g.setImageResamplingQuality(juce::Graphics::highResamplingQuality);
    g.drawImage(art_, getLocalBounds().toFloat());
}

void PianoView::resized() {
    keys_.setBounds(getLocalBounds().reduced(10, 6));
    keys_.setKeyWidth(static_cast<float>(keys_.getWidth()) / 75.0f);  // all 75 white keys of the full range fit the width
}

void PianoView::Keys::drawWhiteNote(int note, juce::Graphics& g, juce::Rectangle<float> area, bool down, bool over, juce::Colour, juce::Colour) {
    if (down || over) { g.setColour((down ? juce::Colour(0xffffc94a) : juce::Colours::white).withAlpha(down ? 0.45f : 0.12f)); g.fillRect(area); }
    if (note % 12 == 0) {
        g.setColour(juce::Colour(0xff45464a));
        g.setFont(juce::Font(juce::FontOptions(9.0f)));
        g.drawText("C" + juce::String(note / 12 - 2), area.withTrimmedTop(area.getHeight() - 14).withTrimmedLeft(3), juce::Justification::centredLeft);
    }
}

void PianoView::Keys::drawBlackNote(int, juce::Graphics& g, juce::Rectangle<float> area, bool down, bool over, juce::Colour) {
    if (down || over) { g.setColour((down ? juce::Colour(0xffffc94a) : juce::Colours::white).withAlpha(down ? 0.55f : 0.18f)); g.fillRect(area); }
}

void ScEditor::Bar::paint(juce::Graphics& g) {
    // a faint sheen over near-black, with a shadow line under it
    g.setGradientFill(juce::ColourGradient(juce::Colour(0xff1d1d1f), 0, 0, juce::Colour(0xff161618), 0, static_cast<float>(getHeight()), false));
    g.fillRect(getLocalBounds());
    g.setColour(juce::Colours::black.withAlpha(0.6f));
    g.fillRect(0, getHeight() - 1, getWidth(), 1);
    g.setColour(bar::kInk);
    g.setFont(juce::Font(bar::font(15, 2, 0.16f)));
    g.drawText("SCHMERZVEKTOR", juce::Rectangle<int>(14, 0, 190, getHeight()), juce::Justification::centredLeft);
}

ScEditor::ScEditor(ScProcessor& owner)
    : AudioProcessorEditor(&owner), processor_(owner), browser_(owner), panel_(owner), screen_(owner),
      keyboard_(owner.keyboardState()) {
    addAndMakeVisible(root_);
    root_.addAndMakeVisible(browser_);
    root_.addAndMakeVisible(panel_);
    root_.addAndMakeVisible(screen_);  // above the panel's bezel
    root_.addAndMakeVisible(keyboard_);
    root_.addAndMakeVisible(bar_);  // last: on top of the panel, which reaches under the bar
    // The version, dim, at the left of the status; the tooltip has the exact build (git describe).
    version_.setText("v" SV_BUILD_VERSION, juce::dontSendNotification);
    version_.setTooltip("SCHMERZVEKTOR " SV_BUILD_VERSION " (build " SV_BUILD_DESCRIBE ")");
    version_.setFont(juce::Font(bar::font(11, 0, 0.04f)));
    version_.setColour(juce::Label::textColourId, bar::kFaint);
    version_.setJustificationType(juce::Justification::centredRight);
    status_.setFont(juce::Font(bar::font(12, 0, 0.02f)));
    status_.setColour(juce::Label::textColourId, bar::kDim);
    status_.setJustificationType(juce::Justification::centredRight);
    folder_.draw = [](juce::Graphics& g, juce::Rectangle<float> r, bool over, bool, bool) { bar::drawPillButton(g, r, "FOLDER", bar::font(10.5f, 2, 0.14f), over, false); };
    folder_.setTooltip("Choose the folder with the unpacked instrument filesystem");
    folder_.onClick = [this] { chooseFolder(); };
    latency_.draw = [this](juce::Graphics& g, juce::Rectangle<float> r, bool over, bool, bool) {
        const int frames = ScProcessor::kLatencyFrames[static_cast<std::size_t>(processor_.latencyChoice())];
        bar::drawPillButton(g, r, frames == 0 ? juce::String("Direct") : "Latency " + juce::String(std::lround(1000.0 * frames / sv::Engine::kSampleRate)) + " ms",
                            bar::font(12.5f, 0, 0.02f), over, false, juce::Justification::centredLeft, 12);
        bar::chevron(g, {r.getRight() - 14, r.getCentreY() - 1}, bar::kSoft);
    };
    latency_.setTooltip("How far the instrument renders ahead of the host. Raise it if the audio crackles. Direct renders inside the host's audio callback "
                        "(no latency, the host's CPU meter shows the load, no safety buffer).");
    latency_.onClick = [this] { showLatencyMenu(); };
    library_.draw = [](juce::Graphics& g, juce::Rectangle<float> r, bool over, bool, bool on) {
        bar::drawPillButton(g, r, "LIBRARY", bar::font(10.5f, 2, 0.14f), over, on, juce::Justification::centredLeft, 7 + 22 + 7);
        bar::presetMark(g, {r.getX() + 5, r.getCentreY() - 11}, bar::kOrange);
    };
    library_.setClickingTogglesState(true);
    library_.setToggleState(owner.browserVisible(), juce::dontSendNotification);
    library_.setTooltip("Show or hide the preset library");
    library_.onClick = [this] { showBrowser(library_.getToggleState(), true); };
    screen_.onPresetCorner = [this] { library_.setToggleState(!library_.getToggleState(), juce::dontSendNotification); showBrowser(library_.getToggleState(), true); };
    keys_.draw = [](juce::Graphics& g, juce::Rectangle<float> r, bool over, bool, bool on) { bar::drawPillButton(g, r, "KEYBOARD", bar::font(10.5f, 2, 0.14f), over, on); };
    keys_.setClickingTogglesState(true);
    keys_.setToggleState(owner.keyboardVisible(), juce::dontSendNotification);
    keys_.setTooltip("Show or hide the piano under the panel");
    keys_.onClick = [this] { showKeyboard(keys_.getToggleState()); };
    for (juce::Component* c : std::initializer_list<juce::Component*>{&version_, &status_, &folder_, &latency_, &library_, &keys_}) bar_.addAndMakeVisible(*c);
    browser_.setVisible(owner.browserVisible());
    keyboard_.setVisible(owner.keyboardVisible());
    setResizable(true, true);
    const int w0 = designWidth();
    setResizeLimits(w0 / 2, designHeight() / 2, w0 * 2, designHeight() * 2);
    getConstrainer()->setFixedAspectRatio(static_cast<double>(w0) / designHeight());
    setSize(w0 * 3 / 4, designHeight() * 3 / 4);
    owner.engine().setScreenVisible(true);
    startTimerHz(30);
}

ScEditor::~ScEditor() {
    stopTimer();
    processor_.engine().setScreenVisible(false);
}

// Shows or hides the library; the window grows or shrinks by its width and keeps its scale.
void ScEditor::showBrowser(bool visible, bool resizeWindow) {
    if (browser_.isVisible() == visible) return;
    const float scale = static_cast<float>(getWidth()) / static_cast<float>(designWidth());
    browser_.setVisible(visible);
    processor_.setBrowserVisible(visible);
    const int w = designWidth();
    setResizeLimits(w / 2, designHeight() / 2, w * 2, designHeight() * 2);
    getConstrainer()->setFixedAspectRatio(static_cast<double>(w) / designHeight());
    if (resizeWindow) setSize(juce::roundToInt(w * scale), juce::roundToInt(designHeight() * scale));
    else resized();
}

// Shows or hides the piano; the window grows or shrinks by its height and keeps its scale.
void ScEditor::showKeyboard(bool visible) {
    if (keyboard_.isVisible() == visible) return;
    const float scale = static_cast<float>(getWidth()) / static_cast<float>(designWidth());
    keyboard_.setVisible(visible);
    processor_.setKeyboardVisible(visible);
    const int w = designWidth();
    setResizeLimits(w / 2, designHeight() / 2, w * 2, designHeight() * 2);
    getConstrainer()->setFixedAspectRatio(static_cast<double>(w) / designHeight());
    setSize(juce::roundToInt(w * scale), juce::roundToInt(designHeight() * scale));
}

void ScEditor::paint(juce::Graphics& g) { g.fillAll(juce::Colour(0xff14161c)); }

void ScEditor::resized() {
    const int w = designWidth(), dx = browser_.isVisible() ? kBrowserWidth : 0;
    root_.setBounds(0, 0, w, designHeight());
    root_.setTransform(juce::AffineTransform::scale(static_cast<float>(getWidth()) / w));
    bar_.setBounds(0, 0, w, kBarHeight);
    browser_.setBounds(0, kBarHeight, kBrowserWidth, designHeight() - kBarHeight);
    auto row = bar_.getLocalBounds().reduced(8, 4);
    const auto pillWidth = [](const char* text) { return juce::roundToInt(bar::textWidth(bar::font(10.5f, 2, 0.14f), text)) + 24; };
    row.removeFromLeft(190 + 14 + 6);
    library_.setBounds(row.removeFromLeft(pillWidth("LIBRARY") + 7 + 22 + 7 - 12));
    row.removeFromLeft(6);
    keys_.setBounds(row.removeFromLeft(pillWidth("KEYBOARD")));
    row.removeFromLeft(10);
    folder_.setBounds(row.removeFromRight(pillWidth("FOLDER")));
    row.removeFromRight(6);
    latency_.setBounds(row.removeFromRight(juce::roundToInt(bar::textWidth(bar::font(12.5f, 0, 0.02f), "Latency 171 ms")) + 12 + 32));
    row.removeFromRight(14);
    version_.setBounds(row.removeFromRight(juce::roundToInt(bar::textWidth(bar::font(11, 0, 0.04f), "v00.0.00")) + 12));
    row.removeFromRight(2);
    status_.setBounds(row);
    panel_.setBounds(dx, 0, PanelView::kWidth, PanelView::kHeight + kBarHeight);
    screen_.setBounds(panel_.screenArea().translated(dx, 0));
    keyboard_.setBounds(dx, kBarHeight + PanelView::kHeight, kMainWidth, kKeyboardHeight);
}

void ScEditor::timerCallback() {
    screen_.refresh();
    panel_.refresh();
    // "running | latency 43 ms | render 76% ..." as "Running     Latency 43 ms     Render 76% ..."
    juce::StringArray parts = juce::StringArray::fromTokens(processor_.statusText(), "|", "");
    for (auto& part : parts) part = part.trim().substring(0, 1).toUpperCase() + part.trim().substring(1);
    status_.setText(parts.joinIntoString("     "), juce::dontSendNotification);
}

void ScEditor::chooseFolder() {
    chooser_ = std::make_unique<juce::FileChooser>("Folder with the unpacked instrument filesystem", processor_.rootfs());
    chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories, [this](const juce::FileChooser& c) {
        if (c.getResult().isDirectory()) processor_.setRootfs(c.getResult());
    });
}

void ScEditor::showLatencyMenu() {
    juce::PopupMenu menu;
    for (std::size_t i = 0; i < ScProcessor::kLatencyFrames.size(); ++i)
        menu.addItem(static_cast<int>(i) + 1,
                     i == 0 ? juce::String("Direct: no latency, the host's CPU meter shows the load, no safety buffer")
                            : "Latency " + juce::String(std::lround(1000.0 * ScProcessor::kLatencyFrames[i] / sv::Engine::kSampleRate)) + " ms" + (i == 2 ? " (default)" : ""),
                     true, static_cast<int>(i) == processor_.latencyChoice());
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&latency_), [this](int result) {
        if (result > 0) { processor_.setLatencyChoice(result - 1); latency_.repaint(); }
    });
}
