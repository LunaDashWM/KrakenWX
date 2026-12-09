#include "krakenwx/x11/connection/Connection.hpp"
#include "krakenwx/core/Log.hpp"

#include <array>
#include <cstdlib>
#include <utility>

#include <xcb/composite.h>
#include <xcb/damage.h>
#include <xcb/dri3.h>
#include <xcb/present.h>
#include <xcb/randr.h>
#include <xcb/shape.h>
#include <xcb/sync.h>
#include <xcb/xfixes.h>
#include <xcb/xinput.h>

// xcb/xkb.h does not compile as C++.
extern "C" xcb_extension_t xcb_xkb_id;

namespace kwx::x11 {
namespace {

struct Required {
  xcb_extension_t *id;
  const char *name;
};

const std::array<Required, 10> required{{
    {&xcb_composite_id, "Composite"},
    {&xcb_damage_id, "DAMAGE"},
    {&xcb_xfixes_id, "XFIXES"},
    {&xcb_present_id, "Present"},
    {&xcb_randr_id, "RANDR"},
    {&xcb_input_id, "XInputExtension"},
    {&xcb_dri3_id, "DRI3"},
    {&xcb_sync_id, "SYNC"},
    {&xcb_shape_id, "SHAPE"},
    {&xcb_xkb_id, "XKEYBOARD"},
}};

xcb_screen_t *screenOf(xcb_connection_t *connection, int number) {
  auto it = xcb_setup_roots_iterator(xcb_get_setup(connection));
  for (; it.rem; --number, xcb_screen_next(&it))
    if (number == 0)
      return it.data;
  return nullptr;
}

} // namespace

std::unique_ptr<Connection> Connection::create(EventLoop &loop,
                                               const char *display) {
  int screenNumber = 0;
  return open(loop, xcb_connect(display, &screenNumber), screenNumber);
}

std::unique_ptr<Connection> Connection::create(EventLoop &loop,
                                               UniqueFd socket) {
  return open(loop, xcb_connect_to_fd(socket.release(), nullptr), 0);
}

std::unique_ptr<Connection>
Connection::open(EventLoop &loop, xcb_connection_t *native, int screenNumber) {
  if (xcb_connection_has_error(native)) {
    xcb_disconnect(native);
    return nullptr;
  }
  std::unique_ptr<Connection> connection(
      new Connection(loop, native, screenOf(native, screenNumber)));
  if (!connection->screen_)
    return nullptr;

  for (const auto &extension : required)
    xcb_prefetch_extension_data(native, extension.id);
  bool complete = true;
  for (const auto &extension : required) {
    const auto *reply = xcb_get_extension_data(native, extension.id);
    if (!reply || !reply->present) {
      logCritical("The X server lacks the %s extension.", extension.name);
      complete = false;
    }
  }
  if (!complete)
    return nullptr;

  auto *raw = connection.get();
  connection->source_ =
      loop.watch(xcb_get_file_descriptor(native), EventLoop::Readable,
                 [raw](std::uint32_t) { raw->readEvents(false); });
  if (!connection->source_)
    return nullptr;
  // Events read while waiting for a reply are only queued.
  connection->flush_ = loop.beforeWait.connect([raw] {
    raw->readEvents(true);
    xcb_flush(raw->connection_);
  });
  return connection;
}

Connection::~Connection() {
  flush_.disconnect();
  source_.reset();
  xcb_disconnect(connection_);
}

void Connection::readEvents(bool queuedOnly) {
  while (xcb_generic_event_t *next =
             queuedOnly ? xcb_poll_for_queued_event(connection_)
                        : xcb_poll_for_event(connection_)) {
    event.emit(*next);
    std::free(next);
  }
}

} // namespace kwx::x11
