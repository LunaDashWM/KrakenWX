#pragma once

#include "krakenwx/gfx/Buffer.hpp"
#include "krakenwx/gfx/Format.hpp"
#include "krakenwx/wayland/server/Display.hpp"

#include <functional>
#include <memory>

#include <sys/types.h>

struct wl_global;

namespace kwx::wayland {

// zwp_linux_dmabuf_v1 v5: GPU buffers from clients, advertised through a
// format table and feedback naming the main device.
class LinuxDmabuf {
public:
  // `formats`: what the renderer samples. `check` imports a new buffer once
  // (makes its texture); false fails the creation.
  using Check = std::function<bool(const std::shared_ptr<gfx::Buffer> &)>;
  static std::unique_ptr<LinuxDmabuf> create(Display &display, dev_t device,
                                             const gfx::FormatSet &formats,
                                             Check check);
  ~LinuxDmabuf();
  LinuxDmabuf(const LinuxDmabuf &) = delete;
  LinuxDmabuf &operator=(const LinuxDmabuf &) = delete;

  const gfx::FormatSet &formats() const { return formats_; }

private:
  friend struct LinuxDmabufProtocol;
  LinuxDmabuf() = default;

  wl_global *global_ = nullptr;
  dev_t device_ = 0;
  gfx::FormatSet formats_;
  Check check_;
  // The format table shared with clients (memfd), and its size.
  UniqueFd table_;
  std::size_t tableSize_ = 0;
};

} // namespace kwx::wayland
