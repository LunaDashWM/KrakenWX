#include "Kms.hpp"

#include "krakenwx/core/Log.hpp"

#include <drm_fourcc.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <string_view>

namespace kwx::wayland::drm {

Properties::Properties(int fd, std::uint32_t object, std::uint32_t type)
    : fd_(fd) {
  drmModeObjectProperties *props = drmModeObjectGetProperties(fd, object, type);
  if (!props)
    return;
  for (std::uint32_t i = 0; i < props->count_props; ++i) {
    drmModePropertyRes *prop = drmModeGetProperty(fd, props->props[i]);
    if (!prop)
      continue;
    entries_.push_back({prop->name, prop->prop_id, props->prop_values[i]});
    drmModeFreeProperty(prop);
  }
  drmModeFreeObjectProperties(props);
}

const Properties::Entry *Properties::find(std::string_view name) const {
  for (const Entry &entry : entries_)
    if (entry.name == name)
      return &entry;
  return nullptr;
}

std::uint32_t Properties::id(std::string_view name) const {
  const Entry *entry = find(name);
  return entry ? entry->id : 0;
}

std::optional<std::uint64_t> Properties::value(std::string_view name) const {
  const Entry *entry = find(name);
  return entry ? std::optional(entry->value) : std::nullopt;
}

std::optional<std::uint64_t>
Properties::enumValue(std::string_view name, std::string_view entryName) const {
  const Entry *entry = find(name);
  if (!entry)
    return std::nullopt;
  drmModePropertyRes *prop = drmModeGetProperty(fd_, entry->id);
  std::optional<std::uint64_t> value;
  for (int i = 0; prop && i < prop->count_enums; ++i)
    if (entryName == prop->enums[i].name)
      value = prop->enums[i].value;
  drmModeFreeProperty(prop);
  return value;
}

std::optional<std::pair<std::uint64_t, std::uint64_t>>
Properties::range(std::string_view name) const {
  const Entry *entry = find(name);
  if (!entry)
    return std::nullopt;
  drmModePropertyRes *prop = drmModeGetProperty(fd_, entry->id);
  std::optional<std::pair<std::uint64_t, std::uint64_t>> range;
  if (prop && (prop->flags & DRM_MODE_PROP_RANGE) && prop->count_values == 2)
    range = {prop->values[0], prop->values[1]};
  drmModeFreeProperty(prop);
  return range;
}

Blob::Blob(int fd, const void *data, std::size_t size) : fd_(fd) {
  if (drmModeCreatePropertyBlob(fd, data, size, &id_) != 0)
    id_ = 0;
}

Blob::~Blob() {
  if (id_)
    drmModeDestroyPropertyBlob(fd_, id_);
}

Kms::Kms(int fd) : fd_(fd) {
  drmSetClientCap(fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1);
  const char *legacy = std::getenv("KRAKENWX_DRM_LEGACY");
  const bool forceLegacy = legacy && std::string_view(legacy) == "1";
  atomic_ = !forceLegacy && drmSetClientCap(fd, DRM_CLIENT_CAP_ATOMIC, 1) == 0;
  if (!atomic_)
    logWarning("drm: legacy modesetting (%s): no VRR, HDR or colour "
               "properties",
               forceLegacy ? "KRAKENWX_DRM_LEGACY" : "the driver has no atomic");
  std::uint64_t cap = 0;
  asyncFlips_ = drmGetCap(fd,
                          atomic_ ? DRM_CAP_ATOMIC_ASYNC_PAGE_FLIP
                                  : DRM_CAP_ASYNC_PAGE_FLIP,
                          &cap) == 0 &&
                cap;
  if (drmGetCap(fd, DRM_CAP_CURSOR_WIDTH, &cap) == 0)
    cursorWidth_ = static_cast<int>(cap);
  if (drmGetCap(fd, DRM_CAP_CURSOR_HEIGHT, &cap) == 0)
    cursorHeight_ = static_cast<int>(cap);

  drmModeRes *resources = drmModeGetResources(fd);
  if (!resources)
    return;
  for (int i = 0; i < resources->count_crtcs; ++i)
    crtcs_.push_back(
        {resources->crtcs[i], i,
         Properties(fd, resources->crtcs[i], DRM_MODE_OBJECT_CRTC)});
  drmModeFreeResources(resources);

  drmModePlaneRes *planes = drmModeGetPlaneResources(fd);
  for (std::uint32_t i = 0; planes && i < planes->count_planes; ++i) {
    drmModePlane *plane = drmModeGetPlane(fd, planes->planes[i]);
    if (!plane)
      continue;
    Plane entry{plane->plane_id,
                Plane::Overlay,
                plane->possible_crtcs,
                {},
                Properties(fd, plane->plane_id, DRM_MODE_OBJECT_PLANE)};
    const auto type = entry.props.value("type");
    if (type == DRM_PLANE_TYPE_PRIMARY)
      entry.type = Plane::Primary;
    else if (type == DRM_PLANE_TYPE_CURSOR)
      entry.type = Plane::Cursor;
    const auto formats = entry.props.value("IN_FORMATS");
    drmModePropertyBlobRes *blob =
        formats
            ? drmModeGetPropertyBlob(fd, static_cast<std::uint32_t>(*formats))
            : nullptr;
    if (blob) {
      drmModeFormatModifierIterator iter{};
      while (drmModeFormatModifierBlobIterNext(blob, &iter))
        entry.formats.add(iter.fmt, iter.mod);
      drmModeFreePropertyBlob(blob);
    } else {
      // Without modifiers: what the driver lays out implicitly, and linear.
      for (std::uint32_t f = 0; f < plane->count_formats; ++f) {
        entry.formats.add(plane->formats[f], DRM_FORMAT_MOD_INVALID);
        entry.formats.add(plane->formats[f], DRM_FORMAT_MOD_LINEAR);
      }
    }
    planes_.push_back(std::move(entry));
    drmModeFreePlane(plane);
  }
  if (planes)
    drmModeFreePlaneResources(planes);
  // Legacy drivers may list no planes: each CRTC still scans out a
  // framebuffer of the common formats through SetCrtc and page flips.
  if (!atomic_)
    for (const Crtc &crtc : crtcs_)
      if (std::ranges::none_of(planes_, [&](const Plane &plane) {
            return plane.type == Plane::Primary &&
                   (plane.possibleCrtcs & (1u << crtc.index));
          })) {
        Plane primary{0, Plane::Primary, 1u << crtc.index, {}, {}};
        for (const std::uint32_t format :
             {DRM_FORMAT_XRGB8888, DRM_FORMAT_ARGB8888}) {
          primary.formats.add(format, DRM_FORMAT_MOD_INVALID);
          primary.formats.add(format, DRM_FORMAT_MOD_LINEAR);
        }
        planes_.push_back(std::move(primary));
      }
}

Kms::~Kms() {
  for (auto &[buffer, framebuffer] : framebuffers_)
    drmModeCloseFB(fd_, framebuffer.id);
}

Plane *Kms::freePlane(Plane::Type type, int crtcIndex) {
  for (Plane &plane : planes_)
    if (plane.type == type && !plane.owner &&
        (plane.possibleCrtcs & (1u << crtcIndex)))
      return &plane;
  return nullptr;
}

Crtc *Kms::crtc(std::uint32_t id) {
  for (Crtc &crtc : crtcs_)
    if (crtc.id == id)
      return &crtc;
  return nullptr;
}

std::uint32_t Kms::framebuffer(gfx::Buffer &buffer) {
  if (auto it = framebuffers_.find(&buffer); it != framebuffers_.end())
    return it->second.id;
  const gfx::Dmabuf *dmabuf = buffer.dmabuf();
  if (!dmabuf)
    return 0;

  std::uint32_t handles[4] = {}, pitches[4] = {}, offsets[4] = {};
  std::uint64_t modifiers[4] = {};
  bool ok = true;
  for (int i = 0; i < dmabuf->planeCount && ok; ++i) {
    ok = drmPrimeFDToHandle(fd_, dmabuf->planes[i].fd.get(), &handles[i]) == 0;
    pitches[i] = dmabuf->planes[i].stride;
    offsets[i] = dmabuf->planes[i].offset;
    modifiers[i] = dmabuf->modifier;
  }
  std::uint32_t id = 0;
  if (ok) {
    const bool explicitModifier = dmabuf->modifier != DRM_FORMAT_MOD_INVALID;
    if (drmModeAddFB2WithModifiers(
            fd_, static_cast<std::uint32_t>(dmabuf->width),
            static_cast<std::uint32_t>(dmabuf->height), dmabuf->format, handles,
            pitches, offsets, explicitModifier ? modifiers : nullptr, &id,
            explicitModifier ? DRM_MODE_FB_MODIFIERS : 0) != 0) {
      logWarning("drm: cannot scan out %dx%d %.4s (%s)", dmabuf->width,
                 dmabuf->height,
                 reinterpret_cast<const char *>(&dmabuf->format),
                 std::strerror(errno));
      id = 0;
    }
  }
  // The framebuffer holds the buffer object; the handles are not needed.
  for (int i = 0; i < dmabuf->planeCount; ++i)
    if (handles[i] &&
        std::find(handles, handles + i, handles[i]) == handles + i)
      drmCloseBufferHandle(fd_, handles[i]);
  if (!id)
    return 0;
  framebuffers_.emplace(
      &buffer, Framebuffer{id, buffer.destroying.connect([this, key = &buffer] {
                             auto it = framebuffers_.find(key);
                             drmModeCloseFB(fd_, it->second.id);
                             framebuffers_.erase(it);
                           })});
  return id;
}

} // namespace kwx::wayland::drm
