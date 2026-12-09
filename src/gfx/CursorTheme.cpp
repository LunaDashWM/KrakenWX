#include "krakenwx/gfx/CursorTheme.hpp"

#include <drm_fourcc.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <unordered_set>

namespace kwx::gfx {
namespace {

constexpr std::uint32_t kMagic = 0x72756358; // "Xcur"
constexpr std::uint32_t kImageType = 0xfffd0002;
constexpr std::uint32_t kMaxSide = 0x7fff;
constexpr int kMaxInherit = 16;

// CSS names (cursor-shape-v1) and the X names older themes use instead.
constexpr std::pair<std::string_view, std::string_view> kAliases[] = {
    {"default", "left_ptr"},
    {"text", "xterm"},
    {"pointer", "hand2"},
    {"wait", "watch"},
    {"progress", "left_ptr_watch"},
    {"help", "question_arrow"},
    {"move", "fleur"},
    {"all-scroll", "fleur"},
    {"grabbing", "fleur"},
    {"grab", "hand1"},
    {"not-allowed", "crossed_circle"},
    {"crosshair", "cross"},
    {"n-resize", "top_side"},
    {"s-resize", "bottom_side"},
    {"e-resize", "right_side"},
    {"w-resize", "left_side"},
    {"ne-resize", "top_right_corner"},
    {"nw-resize", "top_left_corner"},
    {"se-resize", "bottom_right_corner"},
    {"sw-resize", "bottom_left_corner"},
    {"ew-resize", "sb_h_double_arrow"},
    {"ns-resize", "sb_v_double_arrow"},
    {"col-resize", "sb_h_double_arrow"},
    {"row-resize", "sb_v_double_arrow"},
};

std::string environment(const char *name) {
  const char *value = std::getenv(name);
  return value ? value : "";
}

std::vector<std::string> split(std::string_view text, std::string_view by) {
  std::vector<std::string> parts;
  std::size_t start = 0;
  while (start <= text.size()) {
    const std::size_t end = text.find_first_of(by, start);
    std::string_view part =
        text.substr(start, end == std::string_view::npos ? end : end - start);
    while (!part.empty() && part.front() == ' ')
      part.remove_prefix(1);
    while (!part.empty() && (part.back() == ' ' || part.back() == '\r'))
      part.remove_suffix(1);
    if (!part.empty())
      parts.emplace_back(part);
    if (end == std::string_view::npos)
      break;
    start = end + 1;
  }
  return parts;
}

// Where themes are: XCURSOR_PATH, else libXcursor's folders.
std::vector<std::string> bases() {
  const std::string path = environment("XCURSOR_PATH");
  if (!path.empty())
    return split(path, ":");
  const std::string home = environment("HOME");
  std::vector<std::string> result;
  const std::string dataHome = environment("XDG_DATA_HOME");
  if (!dataHome.empty())
    result.push_back(dataHome + "/icons");
  else if (!home.empty())
    result.push_back(home + "/.local/share/icons");
  if (!home.empty())
    result.push_back(home + "/.icons");
  std::string dataDirs = environment("XDG_DATA_DIRS");
  if (dataDirs.empty())
    dataDirs = "/usr/local/share:/usr/share";
  for (const std::string &dir : split(dataDirs, ":"))
    result.push_back(dir + "/icons");
  result.push_back("/usr/share/pixmaps");
  return result;
}

std::vector<std::string> inherits(const std::vector<std::string> &bases,
                                  const std::string &theme) {
  for (const std::string &base : bases) {
    std::ifstream index(base + "/" + theme + "/index.theme");
    std::string line;
    while (std::getline(index, line))
      if (line.starts_with("Inherits"))
        if (const auto equals = line.find('='); equals != std::string::npos)
          return split(std::string_view(line).substr(equals + 1), ",;");
  }
  return {};
}

void addTheme(const std::vector<std::string> &bases, const std::string &theme,
              std::unordered_set<std::string> &seen,
              std::vector<std::string> &folders, int depth) {
  if (depth > kMaxInherit || !seen.insert(theme).second)
    return;
  for (const std::string &base : bases) {
    const std::string folder = base + "/" + theme + "/cursors";
    std::error_code error;
    if (std::filesystem::is_directory(folder, error))
      folders.push_back(folder);
  }
  for (const std::string &parent : inherits(bases, theme))
    addTheme(bases, parent, seen, folders, depth + 1);
}

std::uint32_t word(const std::string &data, std::size_t offset) {
  std::uint32_t value = 0;
  std::memcpy(&value, data.data() + offset, sizeof value);
  return value;
}

// The images of an XCursor file at the nominal size nearest `size`.
std::vector<CursorImage> parse(const std::string &data, int size) {
  if (data.size() < 16 || word(data, 0) != kMagic)
    return {};
  const std::uint32_t headerSize = word(data, 4);
  const std::uint32_t count = word(data, 12);
  if (headerSize < 16 || count > (data.size() - headerSize) / 12)
    return {};
  struct Entry {
    std::uint32_t nominal;
    std::uint32_t position;
  };
  std::vector<Entry> images;
  std::uint32_t best = 0;
  long bestDistance = std::numeric_limits<long>::max();
  for (std::uint32_t i = 0; i < count; ++i) {
    const std::size_t at = headerSize + i * 12;
    if (word(data, at) != kImageType)
      continue;
    const std::uint32_t nominal = word(data, at + 4);
    images.push_back({nominal, word(data, at + 8)});
    const long distance = std::labs(static_cast<long>(nominal) - size);
    if (distance < bestDistance) {
      bestDistance = distance;
      best = nominal;
    }
  }
  std::vector<CursorImage> frames;
  for (const Entry &entry : images) {
    if (entry.nominal != best)
      continue;
    const std::size_t at = entry.position;
    if (at > data.size() || data.size() - at < 36 ||
        word(data, at + 4) != kImageType)
      return {};
    const std::uint32_t width = word(data, at + 16);
    const std::uint32_t height = word(data, at + 20);
    const std::size_t pixels = at + word(data, at);
    if (width == 0 || height == 0 || width > kMaxSide || height > kMaxSide ||
        pixels > data.size() || (data.size() - pixels) / 4 / width < height)
      return {};
    auto buffer = MemoryBuffer::create(
        static_cast<int>(width), static_cast<int>(height), DRM_FORMAT_ARGB8888);
    for (std::uint32_t row = 0; row < height; ++row)
      std::memcpy(buffer->data() + row * buffer->stride(),
                  data.data() + pixels + row * width * 4, width * 4);
    frames.push_back({std::move(buffer),
                      static_cast<int>(std::min(word(data, at + 24), width)),
                      static_cast<int>(std::min(word(data, at + 28), height)),
                      static_cast<int>(entry.nominal),
                      std::chrono::milliseconds(word(data, at + 32))});
  }
  return frames;
}

} // namespace

CursorTheme::CursorTheme(std::string name, int size)
    : name_(std::move(name)), size_(size) {
  if (name_.empty())
    name_ = environment("XCURSOR_THEME");
  if (name_.empty())
    name_ = "default";
  if (size_ <= 0)
    size_ = std::atoi(environment("XCURSOR_SIZE").c_str());
  if (size_ <= 0)
    size_ = 24;
  const auto where = bases();
  std::unordered_set<std::string> seen;
  addTheme(where, name_, seen, folders_, 0);
  addTheme(where, "default", seen, folders_, 0);
}

const std::vector<CursorImage> &CursorTheme::find(std::string_view cursor) {
  const std::string key(cursor);
  if (const auto it = loaded_.find(key); it != loaded_.end())
    return it->second;
  auto frames = load(cursor);
  if (frames.empty())
    for (const auto &[css, x] : kAliases) {
      if (cursor == css)
        frames = load(x);
      else if (cursor == x)
        frames = load(css);
      if (!frames.empty())
        break;
    }
  return loaded_.emplace(key, std::move(frames)).first->second;
}

std::vector<CursorImage> CursorTheme::load(std::string_view cursor) const {
  if (cursor.empty() || cursor.find('/') != std::string_view::npos)
    return {};
  for (const std::string &folder : folders_) {
    std::ifstream file(folder + "/" + std::string(cursor), std::ios::binary);
    if (!file)
      continue;
    const std::string data{std::istreambuf_iterator<char>(file),
                           std::istreambuf_iterator<char>()};
    auto frames = parse(data, size_);
    if (!frames.empty())
      return frames;
  }
  return {};
}

const CursorImage *CursorTheme::frameAt(const std::vector<CursorImage> &frames,
                                        std::chrono::milliseconds elapsed) {
  if (frames.empty())
    return nullptr;
  std::chrono::milliseconds loop{0};
  for (const CursorImage &frame : frames)
    loop += frame.delay;
  if (frames.size() == 1 || loop.count() <= 0)
    return &frames.front();
  auto into = elapsed % loop;
  for (const CursorImage &frame : frames) {
    if (into < frame.delay)
      return &frame;
    into -= frame.delay;
  }
  return &frames.back();
}

} // namespace kwx::gfx
