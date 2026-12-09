#pragma once

#include "krakenwx/gfx/Buffer.hpp"

#include <chrono>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace kwx::gfx {

// One frame of a cursor: premultiplied ARGB8888 pixels and its hotspot.
struct CursorImage {
  std::shared_ptr<MemoryBuffer> buffer;
  int hotspotX = 0;
  int hotspotY = 0;
  // The size it was drawn for: the theme size it stands in for.
  int nominal = 0;
  // How long it shows in an animated cursor.
  std::chrono::milliseconds delay{0};
};

// An XCursor theme at one nominal size, searched in XCURSOR_PATH (or the
// usual icon folders) along with the themes it inherits. Cursors load when
// first asked for.
class CursorTheme {
public:
  // `name` empty takes XCURSOR_THEME, then "default"; `size` 0 takes
  // XCURSOR_SIZE, then 24.
  CursorTheme(std::string name, int size);
  CursorTheme(const CursorTheme &) = delete;
  CursorTheme &operator=(const CursorTheme &) = delete;

  const std::string &name() const { return name_; }
  int size() const { return size_; }
  // The frames of `cursor` (a CSS or X cursor name), empty when no theme
  // has it.
  const std::vector<CursorImage> &find(std::string_view cursor);
  // The frame showing `elapsed` into an animated cursor's loop.
  static const CursorImage *frameAt(const std::vector<CursorImage> &frames,
                                    std::chrono::milliseconds elapsed);

private:
  std::vector<CursorImage> load(std::string_view cursor) const;

  std::string name_;
  int size_;
  // Theme folders to look in, the theme's own first.
  std::vector<std::string> folders_;
  std::unordered_map<std::string, std::vector<CursorImage>> loaded_;
};

} // namespace kwx::gfx
