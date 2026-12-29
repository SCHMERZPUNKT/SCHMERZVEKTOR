#include "ScEditor.h"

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

ScEditor::ScEditor(ScProcessor& owner)
    : AudioProcessorEditor(&owner), processor_(owner), panel_(owner), screen_(owner),
      keyboard_(owner.keyboardState(), juce::MidiKeyboardComponent::horizontalKeyboard) {
    addAndMakeVisible(root_);
    status_.setFont(juce::FontOptions(15.0f));
    status_.setColour(juce::Label::textColourId, juce::Colours::lightgrey);
    folder_.onClick = [this] { chooseFolder(); };
    latency_.onClick = [this] { showLatencyMenu(); };
    root_.addAndMakeVisible(status_);
    root_.addAndMakeVisible(folder_);
    root_.addAndMakeVisible(latency_);
    root_.addAndMakeVisible(panel_);
    root_.addAndMakeVisible(screen_);  // above the panel's bezel
    keyboard_.setAvailableRange(24, 96);
    root_.addAndMakeVisible(keyboard_);
    setResizable(true, true);
    setResizeLimits(kDesignWidth / 2, kDesignHeight / 2, kDesignWidth * 2, kDesignHeight * 2);
    getConstrainer()->setFixedAspectRatio(static_cast<double>(kDesignWidth) / kDesignHeight);
    setSize(kDesignWidth * 3 / 4, kDesignHeight * 3 / 4);
    startTimerHz(30);
}

ScEditor::~ScEditor() { stopTimer(); }

void ScEditor::paint(juce::Graphics& g) { g.fillAll(juce::Colour(0xff14161c)); }

void ScEditor::resized() {
    root_.setBounds(0, 0, kDesignWidth, kDesignHeight);
    root_.setTransform(juce::AffineTransform::scale(static_cast<float>(getWidth()) / kDesignWidth));
    auto bar = juce::Rectangle<int>(0, 0, kDesignWidth, kBarHeight).reduced(8, 3);
    latency_.setBounds(bar.removeFromRight(90));
    bar.removeFromRight(6);
    folder_.setBounds(bar.removeFromRight(80));
    bar.removeFromRight(10);
    status_.setBounds(bar);
    panel_.setBounds(0, 0, PanelView::kWidth, PanelView::kHeight + kBarHeight);
    screen_.setBounds(panel_.screenArea());
    keyboard_.setBounds(0, kBarHeight + PanelView::kHeight, kDesignWidth, kKeyboardHeight);
}

void ScEditor::timerCallback() {
    screen_.refresh();
    panel_.refresh();
    status_.setText(processor_.statusText(), juce::dontSendNotification);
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
        menu.addItem(static_cast<int>(i) + 1, juce::String(1000.0 * ScProcessor::kLatencyFrames[i] / sv::Engine::kSampleRate, 0) + " ms",
                     true, static_cast<int>(i) == processor_.latencyChoice());
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&latency_), [this](int result) {
        if (result > 0) processor_.setLatencyChoice(result - 1);
    });
}
