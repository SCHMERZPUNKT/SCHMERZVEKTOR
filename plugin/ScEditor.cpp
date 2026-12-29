#include "ScEditor.h"

#include "BuildInfo.h"

#include "ScProcessor.h"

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
    processor_.engine().touchDown(0, trackingId_++, p.x, p.y);
}
void ScreenView::mouseDrag(const juce::MouseEvent& e) {
    const auto p = toScreen(e);
    processor_.engine().touchMove(0, p.x, p.y);
}
void ScreenView::mouseUp(const juce::MouseEvent&) { processor_.engine().touchUp(0); }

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
    : AudioProcessorEditor(&owner), processor_(owner), panel_(owner), screen_(owner),
      keyboard_(owner.keyboardState(), juce::MidiKeyboardComponent::horizontalKeyboard) {
    addAndMakeVisible(root_);
    root_.addAndMakeVisible(panel_);
    root_.addAndMakeVisible(screen_);  // above the panel's bezel
    keyboard_.setKeyPressBaseOctave(4);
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
    preset_.draw = [this](juce::Graphics& g, juce::Rectangle<float> r, bool over, bool, bool) {
        const int n = processor_.getCurrentProgram();
        auto name = processor_.getProgramName(n);
        if (name.length() > 22) name = name.substring(0, 21) + "...";
        bar::drawPillButton(g, r, "Preset " + juce::String(n + 1) + "  " + name, bar::font(12.5f, 0, 0.02f), over, false, juce::Justification::centredLeft, 12);
        bar::chevron(g, {r.getRight() - 14, r.getCentreY() - 1}, bar::kSoft);
    };
    preset_.setTooltip("Choose one of the instrument's presets (the host's program list has the same ones). A preset loaded on the instrument's own screen is not shown here.");
    preset_.onClick = [this] { showPresetMenu(); };
    for (juce::Component* c : std::initializer_list<juce::Component*>{&version_, &status_, &folder_, &latency_, &preset_}) bar_.addAndMakeVisible(*c);
    setResizable(true, true);
    setResizeLimits(kDesignWidth / 2, kDesignHeight / 2, kDesignWidth * 2, kDesignHeight * 2);
    getConstrainer()->setFixedAspectRatio(static_cast<double>(kDesignWidth) / kDesignHeight);
    setSize(kDesignWidth * 3 / 4, kDesignHeight * 3 / 4);
    owner.engine().setScreenVisible(true);
    startTimerHz(30);
}

ScEditor::~ScEditor() {
    stopTimer();
    processor_.engine().setScreenVisible(false);
}

void ScEditor::paint(juce::Graphics& g) { g.fillAll(juce::Colour(0xff14161c)); }

void ScEditor::resized() {
    root_.setBounds(0, 0, kDesignWidth, kDesignHeight);
    root_.setTransform(juce::AffineTransform::scale(static_cast<float>(getWidth()) / kDesignWidth));
    bar_.setBounds(0, 0, kDesignWidth, kBarHeight);
    auto row = bar_.getLocalBounds().reduced(8, 4);
    const auto pillWidth = [](const char* text) { return juce::roundToInt(bar::textWidth(bar::font(10.5f, 2, 0.14f), text)) + 24; };
    row.removeFromLeft(190 + 14);
    preset_.setBounds(row.removeFromLeft(280));
    row.removeFromLeft(10);
    folder_.setBounds(row.removeFromRight(pillWidth("FOLDER")));
    row.removeFromRight(6);
    latency_.setBounds(row.removeFromRight(juce::roundToInt(bar::textWidth(bar::font(12.5f, 0, 0.02f), "Latency 171 ms")) + 12 + 32));
    row.removeFromRight(14);
    version_.setBounds(row.removeFromRight(juce::roundToInt(bar::textWidth(bar::font(11, 0, 0.04f), "v00.0.00")) + 12));
    row.removeFromRight(2);
    status_.setBounds(row);
    panel_.setBounds(0, 0, PanelView::kWidth, PanelView::kHeight + kBarHeight);
    screen_.setBounds(panel_.screenArea());
    keyboard_.setBounds(juce::Rectangle<int>(0, kBarHeight + PanelView::kHeight, kDesignWidth, kKeyboardHeight).reduced(10, 6));
    keyboard_.setKeyWidth(static_cast<float>(keyboard_.getWidth()) / 75.0f);  // all 75 white keys of the full range fit the width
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

void ScEditor::showPresetMenu() {
    const auto names = processor_.presetNames();
    juce::PopupMenu menu;
    for (int bankStart = 0; bankStart < names.size(); bankStart += 50) {
        juce::PopupMenu bank;
        for (int i = bankStart; i < std::min(bankStart + 50, names.size()); ++i) bank.addItem(i + 1, juce::String(i + 1) + "  " + names[i], true, i == processor_.getCurrentProgram());
        menu.addSubMenu(juce::String(bankStart + 1) + " - " + juce::String(std::min(bankStart + 50, names.size())), bank);
    }
    if (names.isEmpty()) menu.addItem(1000000, "No presets found in the instrument filesystem", false);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&preset_), [this](int result) {
        if (result > 0 && result < 1000000) {
            processor_.setCurrentProgram(result - 1);
            processor_.updateHostDisplay(juce::AudioProcessor::ChangeDetails().withProgramChanged(true));
            preset_.repaint();
        }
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
