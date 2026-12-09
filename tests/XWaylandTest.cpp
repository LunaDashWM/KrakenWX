#include "Check.hpp"

#include "krakenwx/gfx/Device.hpp"
#include "krakenwx/wayland/seat/Seat.hpp"
#include "krakenwx/wayland/server/Surface.hpp"
#include "krakenwx/wayland/server/protocols/LinuxDmabuf.hpp"
#include "krakenwx/wayland/xwayland/XWayland.hpp"
#include "krakenwx/xproto/Properties.hpp"

#include <drm_fourcc.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <functional>

using namespace kwx;
using namespace kwx::wayland;
using xproto::Atom;

namespace {

int connectSocket(const std::string &path) {
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  std::strncpy(address.sun_path, path.c_str(), sizeof address.sun_path - 1);
  const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  KWX_CHECK(::connect(fd, reinterpret_cast<sockaddr *>(&address),
                      sizeof address) == 0);
  return fd;
}

xcb_connection_t *connectX(const std::string &path) {
  return xcb_connect_to_fd(connectSocket(path), nullptr);
}

void setText(xcb_connection_t *c, xcb_window_t w, xcb_atom_t property,
             xcb_atom_t type, std::string_view text) {
  xcb_change_property(c, XCB_PROP_MODE_REPLACE, w, property, type, 8,
                      static_cast<std::uint32_t>(text.size()), text.data());
}

void setCardinals(xcb_connection_t *c, xcb_window_t w, xcb_atom_t property,
                  xcb_atom_t type,
                  std::initializer_list<std::uint32_t> values) {
  xcb_change_property(c, XCB_PROP_MODE_REPLACE, w, property, type, 32,
                      static_cast<std::uint32_t>(values.size()),
                      std::data(values));
}

// A Wayland client's selection, written without blocking the loop.
struct PipeSource final : DataSource {
  PipeSource(EventLoop &loop, std::string data)
      : loop(loop), data(std::move(data)) {
    addMimeType("text/plain;charset=utf-8");
  }
  void send(const std::string &, UniqueFd fd) override {
    target = std::move(fd);
    fcntl(target.get(), F_SETFL, O_NONBLOCK);
    written = 0;
    watch =
        loop.watch(target.get(), EventLoop::Writable, [this](std::uint32_t) {
          const ssize_t n =
              write(target.get(), data.data() + written, data.size() - written);
          if (n > 0)
            written += static_cast<std::size_t>(n);
          if (written == data.size() || (n < 0 && errno != EAGAIN)) {
            PipeSource *self = this;
            self->target.reset();
            self->watch.reset();
          }
        });
  }
  EventLoop &loop;
  std::string data;
  UniqueFd target;
  std::size_t written = 0;
  std::unique_ptr<EventLoop::Source> watch;
};

} // namespace

int main() {
  const std::string runtime = std::getenv("XDG_RUNTIME_DIR");
  auto loop = EventLoop::create();
  auto display = Display::create(*loop);
  auto compositor =
      Compositor::create(*display, {DRM_FORMAT_ARGB8888, DRM_FORMAT_XRGB8888});
  auto device = gfx::Device::openRenderNode();
  KWX_CHECK(compositor && device);
  gfx::FormatSet formats;
  for (const std::uint32_t format : {DRM_FORMAT_ARGB8888, DRM_FORMAT_XRGB8888})
    if (auto probe = device->allocate(16, 16, format, {}, gfx::Device::Render))
      formats.add(format, probe->dmabuf()->modifier);
  auto dmabufs = LinuxDmabuf::create(*display, device->id(), formats,
                                     [](const auto &) { return true; });
  auto seat = Seat::create(*display, "seat0");
  seat->setCapabilities(Seat::Pointer | Seat::KeyboardCap);

  XWaylandOptions options;
  options.socketDirectory = runtime + "/x11";
  options.lockDirectory = runtime;
  options.abstractSocket = false;
  auto xwayland = XWayland::create(*display, *compositor, options);
  KWX_CHECK(xwayland);
  xwayland->setSeat(seat.get());
  const std::string number = xwayland->displayName().substr(1);
  const std::string lock = runtime + "/.X" + number + "-lock";
  struct stat st{};
  KWX_CHECK(stat(lock.c_str(), &st) == 0);

  std::vector<XWaylandSurface *> surfaces;
  std::vector<Signal<>::Connection> connections;
  auto onSurface = xwayland->newSurface.connect(
      [&](XWaylandSurface &s) { surfaces.push_back(&s); });
  bool ready = false;
  auto onReady = xwayland->ready.connect([&] { ready = true; });
  // Surfaces commit buffers; frames keep coming.
  auto onWl = compositor->newSurface.connect([&](Surface &s) {
    connections.push_back(s.committed.connect([&s] { s.sendFrameDone(0); }));
  });

  xcb_connection_t *c = nullptr;
  std::vector<xcb_generic_event_t *> events;
  // The X client's answers to selection requests, while it owns one.
  std::function<bool(xcb_generic_event_t *)> respond;
  auto run = [&](const auto &done) {
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!done() && std::chrono::steady_clock::now() < deadline) {
      loop->dispatch(5);
      if (c) {
        xcb_flush(c);
        while (xcb_generic_event_t *e = xcb_poll_for_event(c)) {
          if (respond && respond(e)) {
            std::free(e);
            continue;
          }
          events.push_back(e);
        }
      }
    }
    return done();
  };
  auto received = [&](std::uint8_t type, const auto &match) {
    return std::ranges::any_of(events, [&](xcb_generic_event_t *e) {
      return (e->response_type & 0x7f) == type && match(e);
    });
  };
  KWX_CHECK(run([&] { return ready; }));

  c = connectX(options.socketDirectory + "/X" + number);
  KWX_CHECK(!xcb_connection_has_error(c));
  const xproto::Atoms atoms = xproto::Atoms::intern(c);
  const xcb_screen_t *screen = xcb_setup_roots_iterator(xcb_get_setup(c)).data;
  auto makeWindow = [&](int x, int y, int w, int h, bool overrideRedirect) {
    const xcb_window_t window = xcb_generate_id(c);
    const std::uint32_t values[] = {screen->white_pixel, overrideRedirect,
                                    XCB_EVENT_MASK_STRUCTURE_NOTIFY |
                                        XCB_EVENT_MASK_PROPERTY_CHANGE |
                                        XCB_EVENT_MASK_FOCUS_CHANGE};
    xcb_create_window(
        c, XCB_COPY_FROM_PARENT, window, screen->root,
        static_cast<std::int16_t>(x), static_cast<std::int16_t>(y),
        static_cast<std::uint16_t>(w), static_cast<std::uint16_t>(h), 0,
        XCB_WINDOW_CLASS_INPUT_OUTPUT, screen->root_visual,
        XCB_CW_BACK_PIXEL | XCB_CW_OVERRIDE_REDIRECT | XCB_CW_EVENT_MASK,
        values);
    return window;
  };

  // A managed window with its ICCCM and EWMH properties.
  const xcb_window_t main = makeWindow(10, 20, 100, 80, false);
  setText(c, main, XCB_ATOM_WM_NAME, XCB_ATOM_STRING, "plain");
  setText(c, main, atoms[Atom::NET_WM_NAME], atoms[Atom::UTF8_STRING],
          "Kraken \xe2\x9c\x93");
  setText(c, main, XCB_ATOM_WM_CLASS, XCB_ATOM_STRING,
          std::string_view("inst\0Klass\0", 11));
  setCardinals(c, main, atoms[Atom::NET_WM_PID], XCB_ATOM_CARDINAL, {4242});
  setCardinals(c, main, atoms[Atom::WM_PROTOCOLS], XCB_ATOM_ATOM,
               {atoms[Atom::WM_DELETE_WINDOW]});
  setCardinals(c, main, atoms[Atom::NET_WM_WINDOW_TYPE], XCB_ATOM_ATOM,
               {atoms[Atom::NET_WM_WINDOW_TYPE_DIALOG]});
  xcb_map_window(c, main);
  KWX_CHECK(run([&] { return !surfaces.empty() && surfaces[0]->mapped(); }));
  XWaylandSurface &s = *surfaces[0];
  KWX_CHECK(s.window() == main && !s.overrideRedirect());
  KWX_CHECK(s.title() == "Kraken \xe2\x9c\x93" && s.appClass() == "Klass" &&
            s.instance() == "inst" && s.pid() == 4242);
  KWX_CHECK(s.windowTypes() & xproto::Dialog);
  KWX_CHECK(s.width() == 100 && s.height() == 80);
  KWX_CHECK(s.surface() &&
            std::strcmp(s.surface()->roleName(), "xwayland_surface_v1") == 0);

  // A title change follows.
  int titles = 0;
  auto onTitle = s.titleChanged.connect([&] { ++titles; });
  setText(c, main, atoms[Atom::NET_WM_NAME], atoms[Atom::UTF8_STRING], "Again");
  KWX_CHECK(run([&] { return titles == 1; }) && s.title() == "Again");

  // The compositor places the window; the client sees it.
  s.configure(30, 40, 200, 150);
  KWX_CHECK(run([&] {
    return received(XCB_CONFIGURE_NOTIFY, [&](xcb_generic_event_t *e) {
      const auto *n = reinterpret_cast<xcb_configure_notify_event_t *>(e);
      return n->window == main && n->width == 200 && n->height == 150;
    });
  }));
  KWX_CHECK(run([&] { return s.width() == 200 && s.x() == 30; }));

  // Activation gives the window X focus.
  s.activate(true);
  KWX_CHECK(run([&] {
    return received(XCB_FOCUS_IN, [&](xcb_generic_event_t *e) {
      return reinterpret_cast<xcb_focus_in_event_t *>(e)->event == main;
    });
  }));
  {
    const auto active = xproto::takeProperty(
        c, xproto::requestProperty(c, screen->root,
                                   atoms[Atom::NET_ACTIVE_WINDOW]));
    KWX_CHECK(xproto::window(active.get()) == main);
  }

  // Fullscreen is asked for and granted.
  bool wantsFullscreen = false;
  auto onFullscreen = s.requestFullscreen.connect([&](bool on) {
    wantsFullscreen = on;
    s.setFullscreen(on);
  });
  xcb_client_message_event_t message{};
  message.response_type = XCB_CLIENT_MESSAGE;
  message.format = 32;
  message.window = main;
  message.type = atoms[Atom::NET_WM_STATE];
  message.data.data32[0] = 1;
  message.data.data32[1] = atoms[Atom::NET_WM_STATE_FULLSCREEN];
  xcb_send_event(c, 0, screen->root,
                 XCB_EVENT_MASK_SUBSTRUCTURE_REDIRECT |
                     XCB_EVENT_MASK_SUBSTRUCTURE_NOTIFY,
                 reinterpret_cast<const char *>(&message));
  KWX_CHECK(run([&] { return wantsFullscreen; }) && s.fullscreen());
  // The window manager's own connection writes the state.
  KWX_CHECK(run([&] {
    const auto state = xproto::takeProperty(
        c, xproto::requestProperty(c, main, atoms[Atom::NET_WM_STATE]));
    const auto list = xproto::atomList(state.get());
    return std::ranges::count(list, atoms[Atom::NET_WM_STATE_FULLSCREEN]) &&
           std::ranges::count(list, atoms[Atom::NET_WM_STATE_FOCUSED]);
  }));

  // The clipboard from Wayland to X: small, then in INCR chunks.
  const xcb_atom_t data = [&] {
    auto *reply =
        xcb_intern_atom_reply(c, xcb_intern_atom(c, 0, 8, "KWX_DATA"), nullptr);
    const xcb_atom_t atom = reply->atom;
    std::free(reply);
    return atom;
  }();
  auto take = [&](std::uint8_t type, const auto &match) {
    xcb_generic_event_t *found = nullptr;
    run([&] {
      for (auto it = events.begin(); it != events.end(); ++it)
        if (((*it)->response_type & 0x7f) == type && match(*it)) {
          found = *it;
          events.erase(it);
          return true;
        }
      return false;
    });
    KWX_CHECK(found);
    std::free(found);
  };
  auto paste = [&] {
    xcb_convert_selection(c, main, atoms[Atom::CLIPBOARD],
                          atoms[Atom::UTF8_STRING], data, XCB_CURRENT_TIME);
    take(XCB_SELECTION_NOTIFY, [&](xcb_generic_event_t *e) {
      return reinterpret_cast<xcb_selection_notify_event_t *>(e)->property ==
             data;
    });
    // Property events from before the answer (an INCR header) are stale.
    std::erase_if(events, [&](xcb_generic_event_t *e) {
      if ((e->response_type & 0x7f) != XCB_PROPERTY_NOTIFY ||
          reinterpret_cast<xcb_property_notify_event_t *>(e)->atom != data)
        return false;
      std::free(e);
      return true;
    });
    auto read = [&] {
      auto *reply = xcb_get_property_reply(
          c, xcb_get_property(c, 1, main, data, XCB_ATOM_ANY, 0, 0x1fffffff),
          nullptr);
      KWX_CHECK(reply);
      std::string chunk(
          static_cast<const char *>(xcb_get_property_value(reply)),
          static_cast<std::size_t>(xcb_get_property_value_length(reply)));
      const bool incremental = reply->type == atoms[Atom::INCR];
      std::free(reply);
      return std::pair{incremental, chunk};
    };
    auto [incremental, text] = read();
    if (!incremental)
      return text;
    text.clear();
    for (;;) {
      take(XCB_PROPERTY_NOTIFY, [&](xcb_generic_event_t *e) {
        const auto *n = reinterpret_cast<xcb_property_notify_event_t *>(e);
        return n->window == main && n->atom == data &&
               n->state == XCB_PROPERTY_NEW_VALUE;
      });
      const std::string chunk = read().second;
      if (chunk.empty())
        return text;
      text += chunk;
    }
  };
  PipeSource small(*loop, "from Wayland");
  seat->setSelection(&small);
  KWX_CHECK(paste() == "from Wayland");
  std::string bulk(300 * 1024, 'k');
  for (std::size_t i = 0; i < bulk.size(); i += 4096)
    bulk[i] = static_cast<char>('a' + i / 4096 % 26);
  PipeSource large(*loop, bulk);
  seat->setSelection(&large);
  KWX_CHECK(paste() == bulk);

  // And from X to Wayland.
  respond = [&](xcb_generic_event_t *e) {
    if ((e->response_type & 0x7f) != XCB_SELECTION_REQUEST)
      return false;
    const auto &r = *reinterpret_cast<xcb_selection_request_event_t *>(e);
    if (r.target == atoms[Atom::TARGETS]) {
      const xcb_atom_t targets[] = {atoms[Atom::TARGETS],
                                    atoms[Atom::UTF8_STRING]};
      xcb_change_property(c, XCB_PROP_MODE_REPLACE, r.requestor, r.property,
                          XCB_ATOM_ATOM, 32, 2, targets);
    } else {
      xcb_change_property(c, XCB_PROP_MODE_REPLACE, r.requestor, r.property,
                          r.target, 8, 6, "from X");
    }
    xcb_selection_notify_event_t n{};
    n.response_type = XCB_SELECTION_NOTIFY;
    n.requestor = r.requestor;
    n.selection = r.selection;
    n.target = r.target;
    n.property = r.property;
    n.time = r.time;
    xcb_send_event(c, 0, r.requestor, XCB_EVENT_MASK_NO_EVENT,
                   reinterpret_cast<const char *>(&n));
    return true;
  };
  xcb_set_selection_owner(c, main, atoms[Atom::CLIPBOARD], XCB_CURRENT_TIME);
  KWX_CHECK(run([&] {
    DataSource *s = seat->selection();
    return s && s != &large &&
           s->mimeTypes() ==
               std::vector<std::string>{"text/plain;charset=utf-8"};
  }));
  {
    int fds[2];
    KWX_CHECK(pipe2(fds, O_CLOEXEC | O_NONBLOCK) == 0);
    UniqueFd readEnd(fds[0]);
    seat->selection()->send("text/plain;charset=utf-8", UniqueFd(fds[1]));
    std::string pasted;
    bool closed = false;
    run([&] {
      char buffer[256];
      const ssize_t n = ::read(readEnd.get(), buffer, sizeof buffer);
      if (n > 0)
        pasted.append(buffer, static_cast<std::size_t>(n));
      closed = n == 0;
      return closed;
    });
    KWX_CHECK(closed && pasted == "from X");
  }
  respond = nullptr;

  // A transient names its parent; a tooltip is not managed.
  const xcb_window_t dialog = makeWindow(0, 0, 50, 40, false);
  setCardinals(c, dialog, XCB_ATOM_WM_TRANSIENT_FOR, XCB_ATOM_WINDOW, {main});
  xcb_map_window(c, dialog);
  const xcb_window_t tooltip = makeWindow(5, 5, 30, 10, true);
  xcb_map_window(c, tooltip);
  KWX_CHECK(run([&] {
    return surfaces.size() == 3 && surfaces[1]->mapped() &&
           surfaces[2]->mapped();
  }));
  KWX_CHECK(surfaces[1]->parent() == &s && !surfaces[1]->overrideRedirect());
  KWX_CHECK(surfaces[2]->overrideRedirect());
  {
    const auto list = xproto::takeProperty(
        c,
        xproto::requestProperty(c, screen->root, atoms[Atom::NET_CLIENT_LIST]));
    const auto windows = xproto::atomList(list.get());
    KWX_CHECK((windows == std::vector<xcb_atom_t>{main, dialog}));
  }

  // Unmapping hides it; destroying the parent clears the transient's link.
  bool unmapped = false;
  auto onUnmap = surfaces[1]->unmapping.connect([&] { unmapped = true; });
  xcb_unmap_window(c, dialog);
  KWX_CHECK(run([&] { return unmapped && !surfaces[1]->surface(); }));

  // Closing asks the client politely.
  s.close();
  KWX_CHECK(run([&] {
    return received(XCB_CLIENT_MESSAGE, [&](xcb_generic_event_t *e) {
      const auto *m = reinterpret_cast<xcb_client_message_event_t *>(e);
      return m->window == main && m->type == atoms[Atom::WM_PROTOCOLS] &&
             m->data.data32[0] == atoms[Atom::WM_DELETE_WINDOW];
    });
  }));
  bool gone = false;
  auto onGone = s.destroying.connect([&] { gone = true; });
  xcb_destroy_window(c, main);
  KWX_CHECK(run([&] { return gone; }) && surfaces[1]->parent() == nullptr);
  // It owned the clipboard: the seat's selection went with it.
  KWX_CHECK(run([&] { return seat->selection() == nullptr; }));

  // The root cursor.
  std::vector<std::uint32_t> cursor(16 * 16, 0xff000000);
  xwayland->setCursor(cursor.data(), 16, 16, 1, 1);

  for (xcb_generic_event_t *e : events)
    std::free(e);
  xcb_disconnect(c);
  xwayland.reset();
  KWX_CHECK(stat(lock.c_str(), &st) != 0);

  // Lazily: Xwayland starts with the first X client.
  options.lazy = true;
  xwayland = XWayland::create(*display, *compositor, options);
  KWX_CHECK(xwayland && !xwayland->client());
  ready = false;
  auto onLazyReady = xwayland->ready.connect([&] { ready = true; });
  // The X handshake waits for the server, so the socket connects first.
  const int lazyFd = connectSocket(options.socketDirectory + "/X" +
                                   xwayland->displayName().substr(1));
  c = nullptr;
  KWX_CHECK(run([&] { return ready; }) && xwayland->client());
  xcb_connection_t *lazy = xcb_connect_to_fd(lazyFd, nullptr);
  KWX_CHECK(!xcb_connection_has_error(lazy));
  xcb_disconnect(lazy);
  xwayland.reset();
}
