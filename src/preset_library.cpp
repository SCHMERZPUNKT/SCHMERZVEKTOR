#include "preset_library.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <set>
#include <sstream>
#include <stdexcept>

namespace sv {
namespace fs = std::filesystem;

namespace {
constexpr std::uintmax_t kMaxPresetBytes = 256 * 1024;

bool readSmallFile(const fs::path& p, std::string& out) {
    std::error_code ec;
    const auto size = fs::file_size(p, ec);
    if (ec || size == 0 || size > kMaxPresetBytes) return false;
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

std::string lower(std::string s) { for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c))); return s; }
}  // namespace

fs::path PresetLibrary::defaultRoot() {
    if (const char* v = std::getenv("SCHMERZVEKTOR_LIBRARY")) return v;
    const char* home = std::getenv("HOME");
    return fs::path(home ? home : ".") / "Documents" / "SCHMERZVEKTOR";
}

std::string PresetLibrary::nameOf(const std::string& text) {
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        if (line.rfind("name=", 0) != 0) continue;
        std::string n = line.substr(5);
        while (!n.empty() && (n.front() == ' ' || n.front() == '\t')) n.erase(n.begin());
        while (!n.empty() && (n.back() == ' ' || n.back() == '\r' || n.back() == '\t')) n.pop_back();
        return n;
    }
    return {};
}

bool PresetLibrary::isPreset(const std::string& text) {
    if (text.find('\0') != std::string::npos) return false;
    int pairs = 0;
    bool named = false;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        if (line.rfind("name=", 0) == 0) named = true;
        if (line.find('=') != std::string::npos) ++pairs;
    }
    return named && pairs >= 40;  // the instrument's settings file has no name; a preset has about 230 keys
}

std::vector<fs::path> PresetLibrary::sources() const {
    std::vector<fs::path> v;
    if (!factory_.empty()) v.push_back(factory_);
    v.push_back(ownFolder());
    std::ifstream f(root_ / "sources.txt");
    for (std::string line; std::getline(f, line);) if (!line.empty()) v.push_back(line);
    return v;
}

std::string PresetLibrary::label(const fs::path& source) const {
    if (!factory_.empty() && source == factory_) return "Factory";
    if (source == ownFolder()) return "My presets";
    return source.filename().string();
}

void PresetLibrary::addSource(const fs::path& path) {
    std::error_code ec;
    if (!fs::exists(path, ec)) throw std::runtime_error("not found: " + path.string());
    const auto have = sources();
    if (std::find(have.begin(), have.end(), path) != have.end()) return;
    fs::create_directories(root_, ec);
    std::ofstream(root_ / "sources.txt", std::ios::app) << path.string() << "\n";
}

void PresetLibrary::removeSource(const fs::path& path) {
    if (path == factory_ || path == ownFolder()) return;
    std::vector<std::string> keep;
    {
        std::ifstream f(root_ / "sources.txt");
        for (std::string line; std::getline(f, line);) if (!line.empty() && fs::path(line) != path) keep.push_back(line);
    }
    std::ofstream out(root_ / "sources.txt", std::ios::trunc);
    for (auto& l : keep) out << l << "\n";
}

void PresetLibrary::scan(const fs::path& source, const std::string& label, bool factory) {
    std::error_code ec;
    std::vector<Entry> found;
    auto consider = [&](const fs::path& p) {
        std::string text;
        if (!readSmallFile(p, text) || !isPreset(text)) return;
        Entry e;
        e.name = nameOf(text);
        e.source = label;
        e.file = p;
        if (factory) { try { e.number = std::stoi(p.filename().string()); } catch (...) { e.number = 0; } }
        found.push_back(std::move(e));
    };
    if (fs::is_regular_file(source, ec)) consider(source);
    else for (fs::recursive_directory_iterator it(source, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec)) consider(it->path());
    if (factory) std::sort(found.begin(), found.end(), [](const Entry& a, const Entry& b) { return a.number < b.number; });
    else std::sort(found.begin(), found.end(), [](const Entry& a, const Entry& b) { return lower(a.name) < lower(b.name); });
    for (auto& e : found) entries_.push_back(std::move(e));
}

std::size_t PresetLibrary::rescan() {
    entries_.clear();
    if (!factory_.empty()) scan(factory_, "Factory", true);
    scan(ownFolder(), label(ownFolder()), false);
    std::ifstream f(root_ / "sources.txt");
    for (std::string line; std::getline(f, line);) if (!line.empty()) scan(line, fs::path(line).filename().string(), false);
    return entries_.size();
}

std::vector<std::size_t> PresetLibrary::search(const std::string& text, const fs::path& source) const {
    std::vector<std::size_t> out;
    const std::string needle = lower(text);
    auto under = [&](const fs::path& file) {
        if (source.empty()) return true;
        if (file == source) return true;
        auto rel = file.lexically_relative(source);
        return !rel.empty() && *rel.begin() != "..";
    };
    for (std::size_t i = 0; i < entries_.size(); ++i)
        if (lower(entries_[i].name).find(needle) != std::string::npos && under(entries_[i].file)) out.push_back(i);
    return out;
}

std::string PresetLibrary::load(const Entry& entry) const {
    std::string text;
    if (!readSmallFile(entry.file, text) || !isPreset(text)) throw std::runtime_error("cannot read " + entry.file.string());
    return text;
}

fs::path PresetLibrary::importFile(const fs::path& file) {
    std::string text;
    if (!readSmallFile(file, text) || !isPreset(text)) throw std::runtime_error(file.filename().string() + " is not a preset file");
    std::error_code ec;
    fs::create_directories(ownFolder(), ec);
    std::string stem = file.stem().string();
    if (stem.empty() || std::all_of(stem.begin(), stem.end(), [](unsigned char c) { return std::isdigit(c); })) stem = nameOf(text);  // numbered files take their name
    for (auto& c : stem) if (c == '/' || c == ':' || c == '\\') c = '-';
    fs::path target = ownFolder() / (stem + ".vector");
    for (int n = 2; fs::exists(target, ec); ++n) target = ownFolder() / (stem + " (" + std::to_string(n) + ").vector");
    std::ofstream(target, std::ios::binary) << text;
    return target;
}
}  // namespace sv
