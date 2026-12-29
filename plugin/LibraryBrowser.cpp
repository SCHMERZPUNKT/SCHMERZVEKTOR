#include "LibraryBrowser.h"

#include "ScProcessor.h"

namespace {
juce::String toJuce(const std::string& s) { return juce::String::fromUTF8(s.c_str()); }
juce::File toFile(const std::filesystem::path& p) { return juce::File(toJuce(p.string())); }
constexpr int kPad = 8, kGap = 8;
}  // namespace

LibraryBrowser::LibraryBrowser(ScProcessor& processor) : processor_(processor) {
    reload_.draw = [](juce::Graphics& g, juce::Rectangle<float> r, bool over, bool, bool) {
        if (over) g.setColour(juce::Colours::white.withAlpha(0.05f)), g.fillRoundedRectangle(r, 5);
        bar::resetArrow(g, r.getCentre().translated(-13, -11), bar::kSoft);
    };
    reload_.setTooltip("Load the selected preset again");
    reload_.onClick = [this] { if (const auto* e = selectedEntry()) say(processor_.loadLibraryPreset(*e).isEmpty() ? "Loading " + toJuce(e->name) + "..." : "Cannot load " + toJuce(e->name)); };
    favourite_.draw = [this](juce::Graphics& g, juce::Rectangle<float> r, bool over, bool, bool) {
        if (over) g.setColour(juce::Colours::white.withAlpha(0.05f)), g.fillRoundedRectangle(r, 5);
        const auto* entry = selectedEntry();
        const bool fav = entry && isFavourite(*entry);
        bar::heart(g, r.getCentre().translated(-13, -11), fav, fav ? bar::kOrange : entry ? bar::kFaint : juce::Colour(0xff4a4c52));
    };
    favourite_.setTooltip("Favourite this preset");
    favourite_.onClick = [this] { toggleSelectedFavourite(); };
    previous_.draw = [](juce::Graphics& g, juce::Rectangle<float> r, bool over, bool, bool) {
        if (over) g.setColour(juce::Colours::white.withAlpha(0.05f)), g.fillRoundedRectangle(r, 5);
        juce::Path p;
        p.addTriangle(4, 17, 14, 17, 9, 9.5f);
        g.setColour(bar::kSoft);
        g.fillPath(p, juce::AffineTransform::translation(r.getX() + (r.getWidth() - 18) / 2, r.getY()));
    };
    previous_.setTooltip("Previous preset");
    previous_.onClick = [this] { walk(-1); };
    next_.draw = [](juce::Graphics& g, juce::Rectangle<float> r, bool over, bool, bool) {
        if (over) g.setColour(juce::Colours::white.withAlpha(0.05f)), g.fillRoundedRectangle(r, 5);
        juce::Path p;
        p.addTriangle(4, 11, 14, 11, 9, 18.5f);
        g.setColour(bar::kSoft);
        g.fillPath(p, juce::AffineTransform::translation(r.getX() + (r.getWidth() - 18) / 2, r.getY()));
    };
    next_.setTooltip("Next preset");
    next_.onClick = [this] { walk(1); };

    source_.draw = [this](juce::Graphics& g, juce::Rectangle<float> r, bool over, bool, bool) {
        bar::pill(g, r, 9, over ? juce::Colour(0xff151517) : bar::kPillFill);
        g.setColour(juce::Colour(0xffe3e4e6));
        g.setFont(juce::Font(bar::font(13)));
        g.drawText(sourceName(sourceId_), r.withTrimmedLeft(13).withTrimmedRight(30), juce::Justification::centredLeft, true);
        bar::chevron(g, {r.getRight() - 16, r.getCentreY()}, bar::kSoft);
    };
    source_.onClick = [this] { showSourceMenu(); };
    favouritesOnly_.draw = [this](juce::Graphics& g, juce::Rectangle<float> r, bool over, bool, bool) {
        bar::pill(g, r, 9, onlyFavourites_ ? bar::kKeyFill : over ? juce::Colour(0xff151517) : bar::kPillFill);
        bar::heart(g, r.getCentre().translated(-13, -11), onlyFavourites_, onlyFavourites_ ? bar::kOrange : bar::kFaint);
    };
    favouritesOnly_.setTooltip("Show favourites only");
    favouritesOnly_.onClick = [this] { onlyFavourites_ = !onlyFavourites_; applyFilter(); };

    search_.setTextToShowWhenEmpty("Search names", bar::kFaint);
    search_.setFont(juce::Font(bar::font(13)));
    search_.setColour(juce::TextEditor::backgroundColourId, juce::Colours::transparentBlack);
    search_.setColour(juce::TextEditor::textColourId, bar::kInk);
    search_.setColour(juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
    search_.setColour(juce::TextEditor::focusedOutlineColourId, bar::kOrange.withAlpha(0.7f));
    search_.setIndents(13, 8);
    search_.setBorder({0, 0, 0, 0});
    search_.onTextChange = [this] { applyFilter(); };
    addAndMakeVisible(search_);

    list_.setModel(this);
    list_.setRowHeight(26);
    list_.setColour(juce::ListBox::backgroundColourId, juce::Colours::transparentBlack);
    list_.setColour(juce::ListBox::outlineColourId, juce::Colours::transparentBlack);
    list_.getVerticalScrollBar().setColour(juce::ScrollBar::thumbColourId, juce::Colour(0xff3a3b40));
    list_.getVerticalScrollBar().setAutoHide(true);
    addAndMakeVisible(list_);

    import_.draw = [](juce::Graphics& g, juce::Rectangle<float> r, bool over, bool, bool) { bar::drawKey(g, r, "IMPORT", over); };
    import_.setTooltip("Copy preset files (or the instrument's USB backup zip) into the library");
    import_.onClick = [this] { importFiles(); };
    more_.draw = [](juce::Graphics& g, juce::Rectangle<float> r, bool over, bool, bool) { bar::drawKey(g, r, "MORE", over); };
    more_.setTooltip("Add or remove sources, open the library folder");
    more_.onClick = [this] { showMenu(); };
    for (bar::Button* b : {&reload_, &favourite_, &previous_, &next_, &source_, &favouritesOnly_, &import_, &more_}) {
        b->setMouseCursor(juce::MouseCursor::PointingHandCursor);
        addAndMakeVisible(*b);
    }
    loadFavourites();
    refresh();
}

LibraryBrowser::~LibraryBrowser() = default;

void LibraryBrowser::paint(juce::Graphics& g) {
    g.setGradientFill(juce::ColourGradient(juce::Colour(0xff1b1c20), 0, 0, juce::Colour(0xff141518), 0, static_cast<float>(getHeight()), false));
    g.fillAll();
    g.setColour(juce::Colour(0xff050506));
    g.fillRect(getWidth() - 1, 0, 1, getHeight());

    // The preset pill: what is loaded.
    const juce::Rectangle<float> p = pill_.toFloat();
    bar::pill(g, p, 9);
    g.setColour(bar::kDim);
    g.setFont(juce::Font(bar::font(10, 2, 0.2f)));
    g.drawText("PRESET", juce::Rectangle<float>(p.getX() + 13, p.getY() + 6, 52, 28), juce::Justification::centredLeft);
    bar::presetMark(g, {p.getX() + 13 + 52 + 2, p.getY() + 9}, bar::kSoft);
    const auto name = processor_.selectedName();
    g.setColour(bar::kInk);
    g.setFont(juce::Font(bar::font(17, 0, 0.02f)));
    g.drawText(name.isNotEmpty() ? name : juce::String("None chosen"), juce::Rectangle<float>(p.getX() + 13, p.getY() + 40, p.getWidth() - 13 - 7 - 28 - 24 - 24, 32), juce::Justification::centredLeft, true);

    bar::pill(g, searchBox_.toFloat(), 9);
    bar::pill(g, listBox_.toFloat(), 9);
    g.setColour(bar::kDim);
    g.setFont(juce::Font(bar::font(11.5f)));
    g.drawText(status_, footer_.withTrimmedRight(68 + 58 + 12).withTrimmedLeft(5), juce::Justification::centredLeft, true);
}

void LibraryBrowser::resized() {
    auto area = getLocalBounds().reduced(kPad);
    pill_ = area.removeFromTop(78);
    {
        auto top = pill_.reduced(7, 6);
        auto row1 = top.removeFromTop(28);
        reload_.setBounds(row1.removeFromRight(28).withSizeKeepingCentre(28, 26));
        top.removeFromTop(6);
        auto row2 = top.removeFromTop(32);
        next_.setBounds(row2.removeFromRight(24).withSizeKeepingCentre(24, 28));
        previous_.setBounds(row2.removeFromRight(24).withSizeKeepingCentre(24, 28));
        favourite_.setBounds(row2.removeFromRight(28).withSizeKeepingCentre(28, 28));
    }
    area.removeFromTop(kGap);
    auto sourceRow = area.removeFromTop(32);
    favouritesOnly_.setBounds(sourceRow.removeFromRight(38));
    sourceRow.removeFromRight(6);
    source_.setBounds(sourceRow);
    area.removeFromTop(kGap);
    searchBox_ = area.removeFromTop(32);
    search_.setBounds(searchBox_);
    area.removeFromTop(kGap);
    footer_ = area.removeFromBottom(28);
    area.removeFromBottom(kGap);
    listBox_ = area;
    list_.setBounds(listBox_.reduced(5));
    auto keys = footer_;
    more_.setBounds(keys.removeFromRight(58));
    keys.removeFromRight(6);
    import_.setBounds(keys.removeFromRight(68));
}

const sv::PresetLibrary::Entry* LibraryBrowser::selectedEntry() const {
    const auto& entries = processor_.library().entries();
    const int i = processor_.selectedEntry();
    return i >= 0 && static_cast<std::size_t>(i) < entries.size() ? &entries[static_cast<std::size_t>(i)] : nullptr;
}

juce::String LibraryBrowser::sourceName(int id) const {
    if (id < 2 || static_cast<std::size_t>(id - 2) >= sourcePaths_.size()) return "All sources";
    return toJuce(processor_.library().label(sourcePaths_[static_cast<std::size_t>(id - 2)]));
}

juce::String LibraryBrowser::favouriteKey(const sv::PresetLibrary::Entry& entry) const { return toJuce(entry.source) + "\t" + toJuce(entry.name); }

void LibraryBrowser::loadFavourites() {
    const juce::File file = toFile(processor_.library().root()).getChildFile("favourites.txt");
    if (file.existsAsFile()) favourites_.addLines(file.loadFileAsString());
    favourites_.removeEmptyStrings();
}

void LibraryBrowser::saveFavourites() const {
    const juce::File file = toFile(processor_.library().root()).getChildFile("favourites.txt");
    file.getParentDirectory().createDirectory();
    file.replaceWithText(favourites_.joinIntoString("\n") + "\n");
}

void LibraryBrowser::toggleSelectedFavourite() {
    const auto* entry = selectedEntry();
    if (!entry) return;
    const juce::String key = favouriteKey(*entry);
    if (favourites_.contains(key)) favourites_.removeString(key); else favourites_.add(key);
    saveFavourites();
    if (onlyFavourites_) applyFilter(); else list_.repaint();
    repaint();
}

void LibraryBrowser::walk(int delta) {
    if (shown_.empty() || delta == 0) return;
    const int n = static_cast<int>(shown_.size()), current = list_.getSelectedRow();
    list_.selectRow(current < 0 ? (delta > 0 ? 0 : n - 1) : ((current + delta) % n + n) % n);
}

void LibraryBrowser::say(const juce::String& text) { status_ = text; repaint(footer_); }

void LibraryBrowser::refresh() {
    processor_.refreshLibrary();
    rebuildSources();
    applyFilter();
}

void LibraryBrowser::rebuildSources() {
    const std::filesystem::path previous = sourceId_ >= 2 && static_cast<std::size_t>(sourceId_ - 2) < sourcePaths_.size() ? sourcePaths_[static_cast<std::size_t>(sourceId_ - 2)] : std::filesystem::path();
    sourcePaths_ = processor_.library().sources();
    sourceId_ = 1;
    for (std::size_t i = 0; i < sourcePaths_.size(); ++i) if (!previous.empty() && sourcePaths_[i] == previous) sourceId_ = static_cast<int>(i) + 2;
    source_.repaint();
}

void LibraryBrowser::showSourceMenu() {
    juce::PopupMenu menu;
    menu.addItem(1, "All sources", true, sourceId_ == 1);
    for (std::size_t i = 0; i < sourcePaths_.size(); ++i) menu.addItem(static_cast<int>(i) + 2, sourceName(static_cast<int>(i) + 2), true, sourceId_ == static_cast<int>(i) + 2);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&source_).withMinimumWidth(210), [this](int choice) {
        if (choice > 0) { sourceId_ = choice; source_.repaint(); applyFilter(); }
    });
}

void LibraryBrowser::applyFilter() {
    if (updating_) return;
    const std::filesystem::path source = sourceId_ >= 2 && static_cast<std::size_t>(sourceId_ - 2) < sourcePaths_.size() ? sourcePaths_[static_cast<std::size_t>(sourceId_ - 2)] : std::filesystem::path();
    shown_ = processor_.library().search(search_.getText().toStdString(), source);
    const auto& entries = processor_.library().entries();
    if (onlyFavourites_) std::erase_if(shown_, [&](std::size_t i) { return !isFavourite(entries[i]); });
    updating_ = true;
    list_.deselectAllRows();
    list_.updateContent();
    for (std::size_t row = 0; row < shown_.size(); ++row)  // the loaded preset stays selected if it is still listed
        if (static_cast<int>(shown_[row]) == processor_.selectedEntry()) list_.selectRow(static_cast<int>(row), true, true);
    updating_ = false;
    list_.repaint();
    const int shown = static_cast<int>(shown_.size()), total = static_cast<int>(entries.size());
    say(shown == total ? juce::String(total) + " presets" : juce::String(shown) + " of " + juce::String(total) + " presets");
    repaint();
}

void LibraryBrowser::paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool selected) {
    if (row < 0 || static_cast<std::size_t>(row) >= shown_.size()) return;
    const auto& entry = processor_.library().entries()[shown_[static_cast<std::size_t>(row)]];
    if (selected) { g.setColour(juce::Colours::white.withAlpha(0.08f)); g.fillRoundedRectangle(0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 5); }
    const juce::String name = toJuce(entry.name), source = toJuce(entry.source);
    const juce::FontOptions nameFont = bar::font(13), sourceFont = bar::font(11);
    const float heartWidth = 28, sourceWidth = std::min(bar::textWidth(sourceFont, source), static_cast<float>(width) * 0.28f);
    const float tickWidth = selected ? 18.0f : 0.0f;
    const float nameWidth = static_cast<float>(width) - 9 - heartWidth - sourceWidth - 7 - tickWidth - 7;
    g.setColour(selected ? bar::kInk : juce::Colour(0xffd5d6da));
    g.setFont(juce::Font(nameFont));
    g.drawText(name, juce::Rectangle<float>(9, 0, nameWidth, static_cast<float>(height)), juce::Justification::centredLeft, true);
    if (selected) {
        g.setColour(bar::kOrange);
        g.setFont(juce::Font(bar::font(11)));
        const float nameDrawn = std::min(bar::textWidth(nameFont, name), nameWidth);
        g.drawText(juce::String::fromUTF8("\xe2\x9c\x93"), juce::Rectangle<float>(9 + nameDrawn + 7, 0, 14, static_cast<float>(height)), juce::Justification::centredLeft);
    }
    g.setColour(bar::kFaint);
    g.setFont(juce::Font(sourceFont));
    g.drawText(source, juce::Rectangle<float>(static_cast<float>(width) - heartWidth - sourceWidth, 0, sourceWidth, static_cast<float>(height)), juce::Justification::centredRight, true);
    if (isFavourite(entry)) bar::heart(g, {static_cast<float>(width) - heartWidth, (static_cast<float>(height) - 22) / 2}, true, bar::kOrange);
}

void LibraryBrowser::selectedRowsChanged(int lastRowSelected) {
    if (updating_ || lastRowSelected < 0 || static_cast<std::size_t>(lastRowSelected) >= shown_.size()) return;
    const auto& entry = processor_.library().entries()[shown_[static_cast<std::size_t>(lastRowSelected)]];
    const juce::String error = processor_.loadLibraryPreset(entry);
    say(error.isEmpty() ? "Loading " + toJuce(entry.name) + "..." : error);
    processor_.updateHostDisplay(juce::AudioProcessor::ChangeDetails().withProgramChanged(true));
    repaint(pill_);
    favourite_.repaint();
}

void LibraryBrowser::showMenu() {
    const int id = sourceId_;
    const bool specific = id >= 2 && static_cast<std::size_t>(id - 2) < sourcePaths_.size() && processor_.library().removable(sourcePaths_[static_cast<std::size_t>(id - 2)]);
    juce::PopupMenu menu;
    menu.addItem(1, "Add folder as a source...");
    menu.addItem(2, "Add a preset file as a source...");
    menu.addItem(3, "Remove this source from the library", specific);
    menu.addSeparator();
    menu.addItem(5, "Open the library folder");
    menu.addItem(6, "Rescan sources");
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&more_), [this, id, specific](int choice) {
        if (choice == 1) addSource(true);
        else if (choice == 2) addSource(false);
        else if (choice == 3 && specific && static_cast<std::size_t>(id - 2) < sourcePaths_.size()) { processor_.library().removeSource(sourcePaths_[static_cast<std::size_t>(id - 2)]); refresh(); }
        else if (choice == 5) { const juce::File folder = toFile(processor_.library().ownFolder()); folder.createDirectory(); folder.revealToUser(); }
        else if (choice == 6) refresh();
    });
}

void LibraryBrowser::importFiles() {
    chooser_ = std::make_unique<juce::FileChooser>("Import preset files, or the instrument's USB backup (.zip)", juce::File(), "*");
    chooser_->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles | juce::FileBrowserComponent::canSelectMultipleItems,
                          [this](const juce::FileChooser& chooser) {
                              int imported = 0;
                              juce::String errors;
                              const auto importText = [&](const juce::String& stem, const juce::String& text) {
                                  const juce::File temp = juce::File::createTempFile(".vector").getSiblingFile(stem + ".vector");
                                  temp.replaceWithText(text);
                                  try { processor_.library().importFile(temp.getFullPathName().toStdString()); ++imported; }
                                  catch (const std::exception& e) { errors += juce::String(e.what()) + "\n"; }
                                  temp.deleteFile();
                              };
                              for (const juce::File& file : chooser.getResults()) {
                                  if (file.hasFileExtension("zip")) {  // the instrument's backup: a zip of numbered preset files
                                      juce::ZipFile zip(file);
                                      for (int i = 0; i < zip.getNumEntries(); ++i)
                                          if (std::unique_ptr<juce::InputStream> in{zip.createStreamForEntry(i)}) importText(juce::File(zip.getEntry(i)->filename).getFileNameWithoutExtension(), in->readEntireStreamAsString());
                                  } else {
                                      try { processor_.library().importFile(file.getFullPathName().toStdString()); ++imported; }
                                      catch (const std::exception& e) { errors += juce::String(e.what()) + "\n"; }
                                  }
                              }
                              if (imported > 0) refresh();
                              say(imported > 0 ? "Imported " + juce::String(imported) + " preset(s) into the library folder" : juce::String());
                              if (errors.isNotEmpty()) juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Import", errors);
                          });
}

void LibraryBrowser::addSource(bool folder) {
    chooser_ = std::make_unique<juce::FileChooser>(folder ? "Choose a folder of presets" : "Choose a preset file", juce::File(), "*");
    const int flags = juce::FileBrowserComponent::openMode | (folder ? juce::FileBrowserComponent::canSelectDirectories : juce::FileBrowserComponent::canSelectFiles);
    chooser_->launchAsync(flags, [this](const juce::FileChooser& chooser) {
        const juce::File file = chooser.getResult();
        if (file == juce::File()) return;
        try { processor_.library().addSource(file.getFullPathName().toStdString()); }
        catch (const std::exception& e) { juce::AlertWindow::showMessageBoxAsync(juce::MessageBoxIconType::WarningIcon, "Add source", e.what()); return; }
        refresh();
    });
}
