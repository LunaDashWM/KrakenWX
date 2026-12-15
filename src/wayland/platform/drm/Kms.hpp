#pragma once

#include "krakenwx/gfx/Buffer.hpp"
#include "krakenwx/gfx/Format.hpp"

#include <xf86drm.h>
#include <xf86drmMode.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace kwx::wayland::drm {

// Property ids and current values of one KMS object.
class Properties {
public:
  Properties() = default;
  Properties(int fd, std::uint32_t object, std::uint32_t type);

  // 0 when the object has no such property.
  std::uint32_t id(std::string_view name) const;
  std::optional<std::uint64_t> value(std::string_view name) const;
  // The value of an enum property's entry.
  std::optional<std::uint64_t> enumValue(std::string_view name,
                                         std::string_view entry) const;
  // The limits of a range property.
  std::optional<std::pair<std::uint64_t, std::uint64_t>>
  range(std::string_view name) const;

private:
  struct Entry {
    std::string name;
    std::uint32_t id;
    std::uint64_t value;
  };
  const Entry *find(std::string_view name) const;

  int fd_ = -1;
  std::vector<Entry> entries_;
};

struct Crtc {
  std::uint32_t id;
  int index;
  Properties props;
  void *owner = nullptr;
};

struct Plane {
  enum Type { Overlay, Primary, Cursor };
  std::uint32_t id;
  Type type;
  std::uint32_t possibleCrtcs;
  gfx::FormatSet formats;
  Properties props;
  void *owner = nullptr;
};

// A blob property value, destroyed with this.
class Blob {
public:
  Blob() = default;
  Blob(int fd, const void *data, std::size_t size);
  ~Blob();
  Blob(Blob &&other) noexcept
      : fd_(other.fd_), id_(std::exchange(other.id_, 0)) {}
  Blob &operator=(Blob &&other) noexcept {
    std::swap(fd_, other.fd_);
    std::swap(id_, other.id_);
    return *this;
  }

  std::uint32_t id() const { return id_; }

private:
  int fd_ = -1;
  std::uint32_t id_ = 0;
};

// The KMS objects of one device and the framebuffers made for buffers.
// Atomic modesetting where the driver has it; otherwise (old drivers such as
// radeon, or KRAKENWX_DRM_LEGACY=1) the legacy interface: SetCrtc, page
// flips and the cursor ioctls, without VRR, HDR or colour properties.
class Kms {
public:
  explicit Kms(int fd);
  ~Kms();

  int fd() const { return fd_; }
  bool atomic() const { return atomic_; }
  bool asyncFlips() const { return asyncFlips_; }
  int cursorWidth() const { return cursorWidth_; }
  int cursorHeight() const { return cursorHeight_; }
  std::vector<Crtc> &crtcs() { return crtcs_; }
  std::vector<Plane> &planes() { return planes_; }

  // A free plane of `type` for the CRTC at `crtcIndex`.
  Plane *freePlane(Plane::Type type, int crtcIndex);
  Crtc *crtc(std::uint32_t id);
  // The framebuffer showing `buffer` (made once per buffer); 0 when KMS
  // cannot scan it out.
  std::uint32_t framebuffer(gfx::Buffer &buffer);

private:
  struct Framebuffer {
    std::uint32_t id;
    Signal<>::Connection destroying;
  };

  int fd_;
  bool atomic_ = false;
  bool asyncFlips_ = false;
  int cursorWidth_ = 64;
  int cursorHeight_ = 64;
  std::vector<Crtc> crtcs_;
  std::vector<Plane> planes_;
  std::unordered_map<const gfx::Buffer *, Framebuffer> framebuffers_;
};

} // namespace kwx::wayland::drm
