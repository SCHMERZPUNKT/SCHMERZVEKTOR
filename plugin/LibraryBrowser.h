#pragma once

#include <filesystem>
#include <memory>
#include <vector>

#include <juce_gui_basics/juce_gui_basics.h>

#include "BarStyle.h"
#include "preset_library.h"

class ScProcessor;

// The preset library: pick a source (or all), type to search by name, select a preset to load it. Factory presets are one source; "Import..."
// copies preset files (or the instrument's USB backup, a zip of them) into the library's own folder; "More..." adds or removes sources.
// Laid out and drawn like the browser of the other SCHMERZPUNKT plugin.
class LibraryBrowser : public juce::Component, private juce::ListBoxModel {
public:
    explicit LibraryBrowser(ScProcessor& processor);
    ~LibraryBrowser() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void refresh();           // reads every source again and refreshes the lists
    void walk(int delta);     // the arrows: previous or next shown preset, wrapping

private:
    int getNumRows() override { return static_cast<int>(shown_.size()); }
    void paintListBoxItem(int row, juce::Graphics& g, int width, int height, bool selected) override;
    void selectedRowsChanged(int lastRowSelected) override;

    void rebuildSources();
    void applyFilter();
    void showSourceMenu();
    void showMenu();
    void importFiles();
    void addSource(bool folder);
    void say(const juce::String& text);
    juce::String sourceName(int id) const;
    juce::String favouriteKey(const sv::PresetLibrary::Entry& entry) const;
    bool isFavourite(const sv::PresetLibrary::Entry& entry) const { return favourites_.contains(favouriteKey(entry)); }
    void loadFavourites();
    void saveFavourites() const;
    void toggleSelectedFavourite();
    const sv::PresetLibrary::Entry* selectedEntry() const;

    ScProcessor& processor_;
    std::vector<std::filesystem::path> sourcePaths_;  // behind the source menu: id 2 + index
    int sourceId_ = 1;                                // 1 = all sources
    std::vector<std::size_t> shown_;                  // indices into the library's entries
    bool updating_ = false, onlyFavourites_ = false;
    juce::StringArray favourites_;
    juce::String status_;

    juce::Rectangle<int> pill_, listBox_, searchBox_, footer_;
    bar::Button reload_{"reload"}, favourite_{"favourite"}, previous_{"previous"}, next_{"next"}, source_{"source"}, favouritesOnly_{"favourites"}, import_{"import"}, more_{"more"};
    juce::TextEditor search_;
    juce::ListBox list_;
    std::unique_ptr<juce::FileChooser> chooser_;
};
