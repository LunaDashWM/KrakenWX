#pragma once

#include <cstdint>
#include <span>
#include <vector>

namespace kwx::gfx {

// DRM fourcc formats, each with the modifiers it can be used with.
class FormatSet {
public:
  struct Format {
    std::uint32_t fourcc;
    std::vector<std::uint64_t> modifiers; // sorted, unique
  };

  void add(std::uint32_t fourcc, std::uint64_t modifier);
  bool contains(std::uint32_t fourcc, std::uint64_t modifier) const;
  const Format *find(std::uint32_t fourcc) const;
  FormatSet intersect(const FormatSet &other) const;
  bool empty() const { return formats_.empty(); }
  std::span<const Format> formats() const { return formats_; }

private:
  std::vector<Format> formats_; // sorted by fourcc
};

struct FormatInfo {
  std::uint32_t fourcc;
  std::uint32_t opaque;  // the same layout without alpha, or 0
  std::uint8_t bytesPerPixel;
  bool alpha;
  std::uint8_t bitsPerChannel;
};

// Single-plane RGB formats KrakenWX renders, samples and scans out.
const FormatInfo *formatInfo(std::uint32_t fourcc);

} // namespace kwx::gfx
