#include "wayland/xwayland/XwmSelection.hpp"

#include "krakenwx/core/UniqueFd.hpp"
#include "krakenwx/wayland/seat/Seat.hpp"
#include "krakenwx/xproto/Atoms.hpp"
#include "wayland/xwayland/Xwm.hpp"

#include <fcntl.h>
#include <unistd.h>
#include <xcb/xfixes.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <utility>

namespace kwx::wayland {

using xproto::Atom;

namespace {

constexpr const char *kUtf8 = "text/plain;charset=utf-8";
constexpr const char *kText = "text/plain";
// Larger transfers go in INCR chunks of this size.
constexpr std::size_t kChunk = 64 * 1024;

// Writes `data` into a pipe without blocking the loop, then closes it.
struct PipeWriter {
  PipeWriter(EventLoop &loop, UniqueFd fd, std::string data)
      : fd(std::move(fd)), data(std::move(data)) {
    fcntl(this->fd.get(), F_SETFL, O_NONBLOCK);
    if (!flush())
      watch = loop.watch(this->fd.get(), EventLoop::Writable,
                         [this](std::uint32_t) {
                           if (flush())
                             watch.reset();
                         });
  }
  // True when done (written or failed).
  bool flush() {
    while (written < data.size()) {
      const ssize_t n =
          write(fd.get(), data.data() + written, data.size() - written);
      if (n < 0)
        return errno != EAGAIN;
      written += static_cast<std::size_t>(n);
    }
    fd.reset();
    return true;
  }
  bool done() const { return !fd; }

  UniqueFd fd;
  std::string data;
  std::size_t written = 0;
  std::unique_ptr<EventLoop::Source> watch;
};

} // namespace

// One X selection (CLIPBOARD or PRIMARY) and its window.
struct XSelection {
  XSelection(XwmSelections &owner, xcb_atom_t atom, bool primary);
  ~XSelection();

  Seat *seat() const { return owner.seat_; }
  DataSource *seatSource() const {
    if (!seat())
      return nullptr;
    return primary ? seat()->primarySelection() : seat()->selection();
  }
  void setSeatSource(DataSource *source) {
    if (seat())
      primary ? seat()->setPrimarySelection(source)
              : seat()->setSelection(source);
  }

  // X to Wayland.
  void ownerChanged(xcb_window_t newOwner);
  void selectionNotify(const xcb_selection_notify_event_t &event);
  void readTargets();
  void convertNext();
  void readData();
  void incrementalData();
  void finishIncoming();
  // Wayland to X.
  void seatChanged();
  void selectionRequest(const xcb_selection_request_event_t &event);
  bool propertyDeleted(const xcb_property_notify_event_t &event);

  struct XSource;
  struct Incoming {
    std::string mime;
    xcb_atom_t target;
    UniqueFd fd;
  };
  struct Outgoing {
    xcb_selection_request_event_t request;
    xcb_atom_t property;
    UniqueFd fd;
    std::string data;
    std::size_t sent = 0;
    bool incremental = false;
    std::unique_ptr<EventLoop::Source> watch;
  };
  void notify(const xcb_selection_request_event_t &request,
              xcb_atom_t property);
  void readOutgoing(Outgoing &transfer);
  void sendOutgoing(Outgoing &transfer);
  void dropOutgoing(Outgoing &transfer);

  XwmSelections &owner;
  xcb_connection_t *c;
  xcb_atom_t atom;
  bool primary;
  xcb_window_t window;
  std::unique_ptr<XSource> source;
  bool owned = false;
  std::deque<Incoming> incoming;
  bool converting = false;
  bool incremental = false;
  std::string received;
  std::vector<std::unique_ptr<PipeWriter>> writers;
  std::vector<std::unique_ptr<Outgoing>> outgoing;
};

// What an X client owns, offered on the seat.
struct XSelection::XSource final : DataSource {
  explicit XSource(XSelection &selection) : selection(selection) {}
  void send(const std::string &mime, UniqueFd fd) override {
    selection.incoming.push_back(
        {mime,
         selection.owner.atomOf(mime == kUtf8 || mime == kText
                                    ? std::string("UTF8_STRING")
                                    : mime),
         std::move(fd)});
    selection.convertNext();
  }
  XSelection &selection;
};

XSelection::XSelection(XwmSelections &owner, xcb_atom_t atom, bool primary)
    : owner(owner), c(owner.xwm_.connection()), atom(atom), primary(primary),
      window(xcb_generate_id(c)) {
  const std::uint32_t mask = XCB_EVENT_MASK_PROPERTY_CHANGE;
  // Inside the window manager's window: never taken for a client's.
  xcb_create_window(c, XCB_COPY_FROM_PARENT, window, owner.xwm_.wmWindow(), 0,
                    0, 1, 1, 0, XCB_WINDOW_CLASS_INPUT_ONLY,
                    XCB_COPY_FROM_PARENT, XCB_CW_EVENT_MASK, &mask);
  xcb_xfixes_select_selection_input(
      c, window, atom,
      XCB_XFIXES_SELECTION_EVENT_MASK_SET_SELECTION_OWNER |
          XCB_XFIXES_SELECTION_EVENT_MASK_SELECTION_WINDOW_DESTROY |
          XCB_XFIXES_SELECTION_EVENT_MASK_SELECTION_CLIENT_CLOSE);
}

XSelection::~XSelection() {
  if (source && seatSource() == source.get())
    setSeatSource(nullptr);
  source.reset();
  xcb_destroy_window(c, window);
}

void XSelection::ownerChanged(xcb_window_t newOwner) {
  if (newOwner == window)
    return;
  owned = false;
  incoming.clear();
  converting = false;
  if (newOwner == XCB_WINDOW_NONE) {
    // The X owner went: so does what it offered.
    if (source && seatSource() == source.get())
      setSeatSource(nullptr);
    source.reset();
    return;
  }
  xcb_convert_selection(c, window, atom, owner.xwm_.atoms()[Atom::TARGETS],
                        owner.transferProperty_, XCB_CURRENT_TIME);
  converting = true;
}

void XSelection::selectionNotify(const xcb_selection_notify_event_t &event) {
  converting = false;
  if (event.target == owner.xwm_.atoms()[Atom::TARGETS]) {
    if (event.property != XCB_ATOM_NONE)
      readTargets();
  } else if (event.property == XCB_ATOM_NONE) {
    if (!incoming.empty())
      incoming.pop_front();
  } else {
    readData();
    return;
  }
  convertNext();
}

void XSelection::readTargets() {
  xcb_get_property_reply_t *reply = xcb_get_property_reply(
      c,
      xcb_get_property(c, 1, window, owner.transferProperty_, XCB_ATOM_ANY, 0,
                       4096),
      nullptr);
  if (!reply)
    return;
  auto next = std::make_unique<XSource>(*this);
  const auto *targets =
      static_cast<const xcb_atom_t *>(xcb_get_property_value(reply));
  const int count =
      reply->format == 32 ? xcb_get_property_value_length(reply) / 4 : 0;
  for (int i = 0; i < count; ++i) {
    const std::string mime = owner.mimeOf(targets[i]);
    if (!mime.empty())
      next->addMimeType(mime);
  }
  std::free(reply);
  if (next->mimeTypes().empty())
    return;
  // Known as X's before the seat announces it; the old one goes after, so
  // the seat never sees a gap.
  const auto old = std::exchange(source, std::move(next));
  setSeatSource(source.get());
}

void XSelection::convertNext() {
  if (converting || incremental || incoming.empty())
    return;
  xcb_convert_selection(c, window, atom, incoming.front().target,
                        owner.transferProperty_, XCB_CURRENT_TIME);
  converting = true;
  xcb_flush(c);
}

void XSelection::readData() {
  xcb_get_property_reply_t *reply = xcb_get_property_reply(
      c,
      xcb_get_property(c, 1, window, owner.transferProperty_, XCB_ATOM_ANY, 0,
                       0x1fffffff),
      nullptr);
  if (!reply) {
    finishIncoming();
    return;
  }
  if (reply->type == owner.xwm_.atoms()[Atom::INCR]) {
    // Chunks follow as the owner sets the property again.
    incremental = true;
    received.clear();
  } else {
    received.assign(
        static_cast<const char *>(xcb_get_property_value(reply)),
        static_cast<std::size_t>(xcb_get_property_value_length(reply)));
    finishIncoming();
  }
  std::free(reply);
}

void XSelection::incrementalData() {
  xcb_get_property_reply_t *reply = xcb_get_property_reply(
      c,
      xcb_get_property(c, 1, window, owner.transferProperty_, XCB_ATOM_ANY, 0,
                       0x1fffffff),
      nullptr);
  if (!reply)
    return;
  const auto length =
      static_cast<std::size_t>(xcb_get_property_value_length(reply));
  received.append(static_cast<const char *>(xcb_get_property_value(reply)),
                  length);
  std::free(reply);
  if (length == 0) {
    incremental = false;
    finishIncoming();
  }
}

void XSelection::finishIncoming() {
  if (!incoming.empty()) {
    Incoming done = std::move(incoming.front());
    incoming.pop_front();
    writers.push_back(std::make_unique<PipeWriter>(
        owner.xwm_.loop(), std::move(done.fd), std::move(received)));
  }
  received.clear();
  std::erase_if(writers, [](const auto &w) { return w->done(); });
  convertNext();
}

void XSelection::seatChanged() {
  DataSource *current = seatSource();
  if (current && current == source.get())
    return;
  if (!current) {
    if (owned)
      xcb_set_selection_owner(c, XCB_WINDOW_NONE, atom, XCB_CURRENT_TIME);
    owned = false;
    return;
  }
  // A Wayland client's selection: X clients get it from this window.
  xcb_set_selection_owner(c, window, atom, XCB_CURRENT_TIME);
  owned = true;
  xcb_flush(c);
}

void XSelection::notify(const xcb_selection_request_event_t &request,
                        xcb_atom_t property) {
  xcb_selection_notify_event_t event{};
  event.response_type = XCB_SELECTION_NOTIFY;
  event.time = request.time;
  event.requestor = request.requestor;
  event.selection = request.selection;
  event.target = request.target;
  event.property = property;
  xcb_send_event(c, 0, request.requestor, XCB_EVENT_MASK_NO_EVENT,
                 reinterpret_cast<const char *>(&event));
  xcb_flush(c);
}

void XSelection::selectionRequest(
    const xcb_selection_request_event_t &request) {
  const xproto::Atoms &a = owner.xwm_.atoms();
  // Obsolete clients name no property: the target is the property.
  const xcb_atom_t property =
      request.property == XCB_ATOM_NONE ? request.target : request.property;
  DataSource *current = seatSource();
  if (!owned || !current) {
    notify(request, XCB_ATOM_NONE);
    return;
  }
  const auto &mimes = current->mimeTypes();
  auto offers = [&](const char *mime) {
    return std::ranges::find(mimes, mime) != mimes.end();
  };
  if (request.target == a[Atom::TARGETS]) {
    std::vector<xcb_atom_t> targets = {a[Atom::TARGETS], a[Atom::TIMESTAMP]};
    for (const std::string &mime : mimes)
      if (mime == kUtf8 || mime == kText) {
        for (const xcb_atom_t text :
             {a[Atom::UTF8_STRING], a[Atom::TEXT], xcb_atom_t{XCB_ATOM_STRING}})
          if (std::ranges::find(targets, text) == targets.end())
            targets.push_back(text);
      } else {
        targets.push_back(owner.atomOf(mime));
      }
    xcb_change_property(
        c, XCB_PROP_MODE_REPLACE, request.requestor, property, XCB_ATOM_ATOM,
        32, static_cast<std::uint32_t>(targets.size()), targets.data());
    notify(request, property);
    return;
  }
  if (request.target == a[Atom::TIMESTAMP]) {
    const std::uint32_t time = XCB_CURRENT_TIME;
    xcb_change_property(c, XCB_PROP_MODE_REPLACE, request.requestor, property,
                        XCB_ATOM_INTEGER, 32, 1, &time);
    notify(request, property);
    return;
  }
  std::string mime;
  if (request.target == a[Atom::UTF8_STRING] ||
      request.target == a[Atom::TEXT] || request.target == XCB_ATOM_STRING)
    mime = offers(kUtf8) ? kUtf8 : offers(kText) ? kText : "";
  else if (const std::string name = owner.mimeOf(request.target);
           !name.empty() && offers(name.c_str()))
    mime = name;
  int fds[2];
  if (mime.empty() || pipe2(fds, O_CLOEXEC) != 0) {
    notify(request, XCB_ATOM_NONE);
    return;
  }
  fcntl(fds[0], F_SETFL, O_NONBLOCK);
  auto transfer = std::make_unique<Outgoing>();
  transfer->request = request;
  transfer->property = property;
  transfer->fd = UniqueFd(fds[0]);
  Outgoing &t = *transfer;
  outgoing.push_back(std::move(transfer));
  current->send(mime, UniqueFd(fds[1]));
  t.watch =
      owner.xwm_.loop().watch(t.fd.get(), EventLoop::Readable,
                              [this, &t](std::uint32_t) { readOutgoing(t); });
}

void XSelection::readOutgoing(Outgoing &t) {
  char buffer[16384];
  for (;;) {
    const ssize_t n = read(t.fd.get(), buffer, sizeof buffer);
    if (n > 0) {
      t.data.append(buffer, static_cast<std::size_t>(n));
      continue;
    }
    if (n < 0 && errno == EAGAIN)
      return;
    break;
  }
  // Copied first: dropping the watch destroys this handler.
  XSelection *self = this;
  Outgoing *transfer = &t;
  transfer->watch.reset();
  transfer->fd.reset();
  self->sendOutgoing(*transfer);
}

void XSelection::sendOutgoing(Outgoing &t) {
  const xcb_selection_request_event_t &r = t.request;
  if (t.data.size() <= kChunk) {
    xcb_change_property(c, XCB_PROP_MODE_REPLACE, r.requestor, t.property,
                        r.target, 8, static_cast<std::uint32_t>(t.data.size()),
                        t.data.data());
    notify(r, t.property);
    dropOutgoing(t);
    return;
  }
  // INCR: the size, then a chunk each time the requestor deletes the
  // property, and an empty one to end.
  t.incremental = true;
  owner.xwm_.watchProperties(r.requestor);
  const auto size = static_cast<std::uint32_t>(t.data.size());
  xcb_change_property(c, XCB_PROP_MODE_REPLACE, r.requestor, t.property,
                      owner.xwm_.atoms()[Atom::INCR], 32, 1, &size);
  notify(r, t.property);
}

bool XSelection::propertyDeleted(const xcb_property_notify_event_t &event) {
  for (auto &owned_ : outgoing) {
    Outgoing &t = *owned_;
    if (!t.incremental || t.request.requestor != event.window ||
        t.property != event.atom || event.state != XCB_PROPERTY_DELETE)
      continue;
    const std::size_t length = std::min(kChunk, t.data.size() - t.sent);
    xcb_change_property(c, XCB_PROP_MODE_REPLACE, t.request.requestor,
                        t.property, t.request.target, 8,
                        static_cast<std::uint32_t>(length),
                        t.data.data() + t.sent);
    xcb_flush(c);
    t.sent += length;
    if (length == 0)
      dropOutgoing(t);
    return true;
  }
  return false;
}

void XSelection::dropOutgoing(Outgoing &t) {
  std::erase_if(outgoing, [&](const auto &o) { return o.get() == &t; });
}

XwmSelections::XwmSelections(Xwm &xwm) : xwm_(xwm) {
  xcb_connection_t *c = xwm.connection();
  free(xcb_xfixes_query_version_reply(c, xcb_xfixes_query_version(c, 5, 0),
                                      nullptr));
  xfixesEvent_ = xcb_get_extension_data(c, &xcb_xfixes_id)->first_event;
  transferProperty_ = atomOf("_KWX_SELECTION");
  const xproto::Atoms &a = xwm.atoms();
  selections_[0] =
      std::make_unique<XSelection>(*this, a[Atom::CLIPBOARD], false);
  selections_[1] = std::make_unique<XSelection>(*this, XCB_ATOM_PRIMARY, true);
}

XwmSelections::~XwmSelections() = default;

void XwmSelections::setSeat(Seat *seat) {
  for (auto &selection : selections_)
    if (selection->source && selection->seatSource() == selection->source.get())
      selection->setSeatSource(nullptr);
  seat_ = seat;
  selectionChanged_ = {};
  primaryChanged_ = {};
  seatDestroying_ = {};
  if (!seat)
    return;
  selectionChanged_ =
      seat->selectionChanged.connect([this] { selections_[0]->seatChanged(); });
  primaryChanged_ = seat->primarySelectionChanged.connect(
      [this] { selections_[1]->seatChanged(); });
  seatDestroying_ = seat->destroying.connect([this] { setSeat(nullptr); });
  for (auto &selection : selections_)
    selection->seatChanged();
}

std::string XwmSelections::mimeOf(xcb_atom_t target) {
  const xproto::Atoms &a = xwm_.atoms();
  if (target == a[Atom::UTF8_STRING])
    return kUtf8;
  if (target == a[Atom::TEXT] || target == XCB_ATOM_STRING)
    return kText;
  auto it = names_.find(target);
  if (it == names_.end()) {
    xcb_connection_t *c = xwm_.connection();
    xcb_get_atom_name_reply_t *reply =
        xcb_get_atom_name_reply(c, xcb_get_atom_name(c, target), nullptr);
    std::string name;
    if (reply) {
      name.assign(
          xcb_get_atom_name_name(reply),
          static_cast<std::size_t>(xcb_get_atom_name_name_length(reply)));
      std::free(reply);
    }
    it = names_.emplace(target, std::move(name)).first;
  }
  // Only MIME types cross over.
  return it->second.find('/') == std::string::npos ? std::string() : it->second;
}

xcb_atom_t XwmSelections::atomOf(const std::string &mime) {
  if (const auto it = atoms_.find(mime); it != atoms_.end())
    return it->second;
  xcb_connection_t *c = xwm_.connection();
  xcb_intern_atom_reply_t *reply = xcb_intern_atom_reply(
      c,
      xcb_intern_atom(c, 0, static_cast<std::uint16_t>(mime.size()),
                      mime.data()),
      nullptr);
  const xcb_atom_t atom = reply ? reply->atom : xcb_atom_t{XCB_ATOM_NONE};
  std::free(reply);
  atoms_.emplace(mime, atom);
  names_.emplace(atom, mime);
  return atom;
}

bool XwmSelections::handle(const xcb_generic_event_t *event) {
  const std::uint8_t type = event->response_type & 0x7f;
  if (type == xfixesEvent_ + XCB_XFIXES_SELECTION_NOTIFY) {
    const auto &e =
        *reinterpret_cast<const xcb_xfixes_selection_notify_event_t *>(event);
    for (auto &selection : selections_)
      if (selection->atom == e.selection)
        selection->ownerChanged(e.owner);
    return true;
  }
  switch (type) {
  case XCB_SELECTION_NOTIFY: {
    const auto &e =
        *reinterpret_cast<const xcb_selection_notify_event_t *>(event);
    for (auto &selection : selections_)
      if (selection->window == e.requestor) {
        selection->selectionNotify(e);
        return true;
      }
    return false;
  }
  case XCB_SELECTION_REQUEST: {
    const auto &e =
        *reinterpret_cast<const xcb_selection_request_event_t *>(event);
    for (auto &selection : selections_)
      if (selection->atom == e.selection) {
        selection->selectionRequest(e);
        return true;
      }
    return false;
  }
  case XCB_PROPERTY_NOTIFY: {
    const auto &e =
        *reinterpret_cast<const xcb_property_notify_event_t *>(event);
    for (auto &selection : selections_) {
      if (selection->window == e.window) {
        if (selection->incremental && e.atom == transferProperty_ &&
            e.state == XCB_PROPERTY_NEW_VALUE)
          selection->incrementalData();
        return true;
      }
      if (selection->propertyDeleted(e))
        return true;
    }
    return false;
  }
  default:
    return false;
  }
}

} // namespace kwx::wayland
