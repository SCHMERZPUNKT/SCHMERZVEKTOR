// A browsable library of the instrument's presets: plain text files of key=value lines (the factory presets in the instrument's own
// filesystem, and any the user keeps). A source is a folder, scanned recursively, or one file. Nothing in a source is modified;
// "import" copies a file into the library's own folder. The index keeps names and where each preset lives; the text is read when it is loaded.
//
//   <root>/presets/      the library's own folder: always a source; imports land here
//   <root>/sources.txt   the other sources added by the user, one path per line
//   the factory source   the instrument's own preset folder (read only), named "Factory"
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace sv {
class PresetLibrary {
public:
    struct Entry {
        std::string name;    // the preset's own name= line
        std::string source;  // what to show as its source: "Factory", a folder or file name
        std::filesystem::path file;
        int number = 0;      // for factory presets, the file's number (1 based); 0 otherwise
    };

    explicit PresetLibrary(std::filesystem::path root) : root_(std::move(root)) {}

    // ~/Documents/SCHMERZVEKTOR, or $SCHMERZVEKTOR_LIBRARY
    static std::filesystem::path defaultRoot();
    const std::filesystem::path& root() const { return root_; }
    std::filesystem::path ownFolder() const { return root_ / "presets"; }

    void setFactoryFolder(std::filesystem::path folder) { factory_ = std::move(folder); }
    // The sources: the factory folder (if any), the own folder, then the added ones.
    std::vector<std::filesystem::path> sources() const;
    void addSource(const std::filesystem::path& path);     // a folder or a preset file; remembered
    void removeSource(const std::filesystem::path& path);  // forgets it (the files stay); the factory and own folders cannot be removed

    std::string label(const std::filesystem::path& source) const;  // "Factory", "My presets", or the folder or file name
    bool removable(const std::filesystem::path& source) const { return source != factory_ && source != ownFolder(); }

    // Reads every source again; files that are not presets are skipped. Returns the number indexed.
    std::size_t rescan();
    const std::vector<Entry>& entries() const { return entries_; }

    // Indices into entries() whose name contains `text` (case-insensitive) and, when `source` is not empty, that belong to that source.
    std::vector<std::size_t> search(const std::string& text, const std::filesystem::path& source = {}) const;

    // The preset's text. Throws if the file is gone or no longer a preset.
    std::string load(const Entry& entry) const;

    // Copies a preset file into the own folder (never overwriting: a clash gets " (2)" and so on); returns the copy. Throws if it is not a preset.
    std::filesystem::path importFile(const std::filesystem::path& file);

    // True if `text` looks like a preset: it has a name= line and a good number of key=value lines.
    static bool isPreset(const std::string& text);
    static std::string nameOf(const std::string& text);

private:
    void scan(const std::filesystem::path& source, const std::string& label, bool factory);
    std::filesystem::path root_, factory_;
    std::vector<Entry> entries_;
};
}  // namespace sv
