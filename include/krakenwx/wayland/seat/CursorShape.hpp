#pragma once

#include "krakenwx/core/Signal.hpp"
#include "krakenwx/wayland/server/Display.hpp"

#include <wayland-server-core.h>

#include <cstdint>
#include <memory>

namespace kwx::wayland {

class Seat;

// wp_cursor_shape_manager_v1: clients name a cursor instead of drawing one.
// Tablet tools are not supported; their devices are inert.
class CursorShapeManager {
public:
  // wp_cursor_shape_device_v1.shape; 0 is not a shape.
  using Shape = std::uint32_t;
  // The cursor theme name of `shape` ("default", "text"...).
  static const char *name(Shape shape);

  static std::unique_ptr<CursorShapeManager> create(Display &display);
  ~CursorShapeManager();
  CursorShapeManager(const CursorShapeManager &) = delete;
  CursorShapeManager &operator=(const CursorShapeManager &) = delete;

  struct Request {
    Seat &seat;
    wl_client *client;
    Shape shape;
  };
  // A client with pointer focus asked for a shape.
  Signal<const Request &> requestShape;

private:
  friend struct CursorShapeProtocol;
  CursorShapeManager() = default;

  wl_global *global_ = nullptr;
  wl_list resources_;
  wl_list devices_;
};

} // namespace kwx::wayland
