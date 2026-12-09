#include "krakenwx/gfx/Format.hpp"

#include <algorithm>
#include <array>

#include <drm_fourcc.h>

namespace kwx::gfx {

void FormatSet::add(std::uint32_t fourcc, std::uint64_t modifier) {
  auto it = std::lower_bound(formats_.begin(), formats_.end(), fourcc,
                             [](const Format &format, std::uint32_t code) {
                               return format.fourcc < code;
                             });
  if (it == formats_.end() || it->fourcc != fourcc)
    it = formats_.insert(it, Format{fourcc, {}});
  auto &modifiers = it->modifiers;
  const auto at =
      std::lower_bound(modifiers.begin(), modifiers.end(), modifier);
  if (at == modifiers.end() || *at != modifier)
    modifiers.insert(at, modifier);
}

const FormatSet::Format *FormatSet::find(std::uint32_t fourcc) const {
  const auto it =
      std::lower_bound(formats_.begin(), formats_.end(), fourcc,
                       [](const Format &format, std::uint32_t code) {
                         return format.fourcc < code;
                       });
  return it != formats_.end() && it->fourcc == fourcc ? &*it : nullptr;
}

bool FormatSet::contains(std::uint32_t fourcc, std::uint64_t modifier) const {
  const auto *format = find(fourcc);
  return format && std::binary_search(format->modifiers.begin(),
                                      format->modifiers.end(), modifier);
}

FormatSet FormatSet::intersect(const FormatSet &other) const {
  FormatSet result;
  for (const auto &format : formats_) {
    const auto *match = other.find(format.fourcc);
    if (!match)
      continue;
    Format both{format.fourcc, {}};
    std::set_intersection(format.modifiers.begin(), format.modifiers.end(),
                          match->modifiers.begin(), match->modifiers.end(),
                          std::back_inserter(both.modifiers));
    if (!both.modifiers.empty())
      result.formats_.push_back(std::move(both));
  }
  return result;
}

const FormatInfo *formatInfo(std::uint32_t fourcc) {
  static constexpr std::array<FormatInfo, 13> table{{
      {DRM_FORMAT_ARGB8888, DRM_FORMAT_XRGB8888, 4, true, 8},
      {DRM_FORMAT_XRGB8888, 0, 4, false, 8},
      {DRM_FORMAT_ABGR8888, DRM_FORMAT_XBGR8888, 4, true, 8},
      {DRM_FORMAT_XBGR8888, 0, 4, false, 8},
      {DRM_FORMAT_ARGB2101010, DRM_FORMAT_XRGB2101010, 4, true, 10},
      {DRM_FORMAT_XRGB2101010, 0, 4, false, 10},
      {DRM_FORMAT_ABGR2101010, DRM_FORMAT_XBGR2101010, 4, true, 10},
      {DRM_FORMAT_XBGR2101010, 0, 4, false, 10},
      {DRM_FORMAT_ABGR16161616F, DRM_FORMAT_XBGR16161616F, 8, true, 16},
      {DRM_FORMAT_XBGR16161616F, 0, 8, false, 16},
      {DRM_FORMAT_RGB565, 0, 2, false, 5},
      {DRM_FORMAT_ABGR16161616, DRM_FORMAT_XBGR16161616, 8, true, 16},
      {DRM_FORMAT_XBGR16161616, 0, 8, false, 16},
  }};
  for (const auto &info : table)
    if (info.fourcc == fourcc)
      return &info;
  return nullptr;
}

} // namespace kwx::gfx
