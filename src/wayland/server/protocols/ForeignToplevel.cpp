#include "krakenwx/wayland/server/protocols/ForeignToplevel.hpp"

#include "krakenwx/wayland/seat/Seat.hpp"
#include "krakenwx/wayland/server/OutputGlobal.hpp"

#include "wayland/Resources.hpp"

#include "ext-foreign-toplevel-list-v1-protocol.h"
#include "wlr-foreign-toplevel-management-unstable-v1-protocol.h"

#include <algorithm>
#include <cstdio>

namespace kwx::wayland {

namespace {

ForeignToplevel *toplevel(wl_resource *handle) {
  return static_cast<ForeignToplevel *>(wl_resource_get_user_data(handle));
}

} // namespace

struct ForeignToplevelProtocol {
  static constexpr struct ext_foreign_toplevel_handle_v1_interface kExtHandle =
      {.destroy = destroyResource};

  static constexpr struct zwlr_foreign_toplevel_handle_v1_interface kWlrHandle =
      {
          .set_maximized =
              [](wl_client *, wl_resource *r) {
                if (auto *t = toplevel(r))
                  t->requestMaximize.emit(true);
              },
          .unset_maximized =
              [](wl_client *, wl_resource *r) {
                if (auto *t = toplevel(r))
                  t->requestMaximize.emit(false);
              },
          .set_minimized =
              [](wl_client *, wl_resource *r) {
                if (auto *t = toplevel(r))
                  t->requestMinimize.emit(true);
              },
          .unset_minimized =
              [](wl_client *, wl_resource *r) {
                if (auto *t = toplevel(r))
                  t->requestMinimize.emit(false);
              },
          .activate =
              [](wl_client *, wl_resource *r, wl_resource *seat) {
                auto *t = toplevel(r);
                Seat *s = Seat::from(seat);
                if (t && s)
                  t->requestActivate.emit(*s);
              },
          .close =
              [](wl_client *, wl_resource *r) {
                if (auto *t = toplevel(r))
                  t->requestClose.emit();
              },
          .set_rectangle =
              [](wl_client *, wl_resource *r, wl_resource *surface,
                 std::int32_t x, std::int32_t y, std::int32_t width,
                 std::int32_t height) {
                if (width < 0 || height < 0) {
                  wl_resource_post_error(
                      r,
                      ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_ERROR_INVALID_RECTANGLE,
                      "negative size");
                  return;
                }
                if (auto *t = toplevel(r))
                  t->setRectangle.emit(*Surface::from(surface),
                                       Rect(x, y, width, height));
              },
          .destroy = destroyResource,
          .set_fullscreen =
              [](wl_client *, wl_resource *r, wl_resource *output) {
                if (auto *t = toplevel(r))
                  t->requestFullscreen.emit(
                      true, output ? OutputGlobal::from(output) : nullptr);
              },
          .unset_fullscreen =
              [](wl_client *, wl_resource *r) {
                if (auto *t = toplevel(r))
                  t->requestFullscreen.emit(false, nullptr);
              },
  };

  static void stopExt(wl_client *, wl_resource *list) {
    if (wl_resource_get_user_data(list)) {
      wl_resource_set_user_data(list, nullptr);
      unlink(list);
      wl_list_init(wl_resource_get_link(list));
      ext_foreign_toplevel_list_v1_send_finished(list);
    }
  }

  static constexpr struct ext_foreign_toplevel_list_v1_interface kExtList = {
      .stop = stopExt,
      .destroy = destroyResource,
  };

  static constexpr struct zwlr_foreign_toplevel_manager_v1_interface
      kWlrManager = {
          .stop =
              [](wl_client *, wl_resource *manager) {
                if (wl_resource_get_user_data(manager)) {
                  wl_resource_set_user_data(manager, nullptr);
                  unlink(manager);
                  wl_list_init(wl_resource_get_link(manager));
                  zwlr_foreign_toplevel_manager_v1_send_finished(manager);
                }
              },
  };

  static wl_resource *handle(ForeignToplevel &t, wl_resource *parent,
                             const wl_interface *iface, const void *impl,
                             wl_list *list) {
    wl_client *client = wl_resource_get_client(parent);
    wl_resource *h =
        wl_resource_create(client, iface, wl_resource_get_version(parent), 0);
    if (!h) {
      wl_client_post_no_memory(client);
      return nullptr;
    }
    wl_resource_set_implementation(h, impl, &t, unlink);
    wl_list_insert(list, wl_resource_get_link(h));
    return h;
  }

  template <bool Ext>
  static void bind(wl_client *client, void *data, std::uint32_t version,
                   std::uint32_t id) {
    auto *owner = static_cast<ForeignToplevels *>(data);
    wl_resource *r =
        wl_resource_create(client,
                           Ext ? &ext_foreign_toplevel_list_v1_interface
                               : &zwlr_foreign_toplevel_manager_v1_interface,
                           static_cast<int>(version), id);
    if (!r) {
      wl_client_post_no_memory(client);
      return;
    }
    if constexpr (Ext) {
      wl_resource_set_implementation(r, &kExtList, owner, unlink);
      wl_list_insert(&owner->extLists_, wl_resource_get_link(r));
      for (ForeignToplevel *t : owner->toplevels_)
        t->announceExt(r, true);
    } else {
      wl_resource_set_implementation(r, &kWlrManager, owner, unlink);
      wl_list_insert(&owner->wlrManagers_, wl_resource_get_link(r));
      for (ForeignToplevel *t : owner->toplevels_)
        t->announce(r, true);
      // Parents once every handle exists.
      for (ForeignToplevel *t : owner->toplevels_)
        if (t->parent_ && version >= 3)
          if (wl_resource *h = t->handleFor(r))
            zwlr_foreign_toplevel_handle_v1_send_parent(
                h, t->parent_->handleFor(r));
    }
  }
};

ForeignToplevel::ForeignToplevel(ForeignToplevels &owner,
                                 std::string identifier)
    : owner_(&owner), identifier_(std::move(identifier)) {
  wl_list_init(&extHandles_);
  wl_list_init(&wlrHandles_);
  owner.toplevels_.push_back(this);
  wl_resource *r;
  wl_resource_for_each(r, &owner.extLists_) announceExt(r, false);
  wl_resource_for_each(r, &owner.wlrManagers_) announce(r, false);
  scheduleDone();
}

ForeignToplevel::~ForeignToplevel() {
  if (done_)
    wl_event_source_remove(done_);
  if (owner_) {
    std::erase(owner_->toplevels_, this);
    for (ForeignToplevel *t : owner_->toplevels_)
      if (t->parent_ == this)
        t->setParent(nullptr);
  }
  wl_resource *r;
  wl_resource_for_each(r, &extHandles_) {
    ext_foreign_toplevel_handle_v1_send_closed(r);
  }
  wl_resource_for_each(r, &wlrHandles_) {
    zwlr_foreign_toplevel_handle_v1_send_closed(r);
  }
  detach(&extHandles_);
  detach(&wlrHandles_);
}

ForeignToplevel *ForeignToplevel::fromExtHandle(wl_resource *handle) {
  return wl_resource_instance_of(handle,
                                 &ext_foreign_toplevel_handle_v1_interface,
                                 &ForeignToplevelProtocol::kExtHandle)
             ? toplevel(handle)
             : nullptr;
}

void ForeignToplevel::announceExt(wl_resource *list, bool done) {
  wl_resource *h = ForeignToplevelProtocol::handle(
      *this, list, &ext_foreign_toplevel_handle_v1_interface,
      &ForeignToplevelProtocol::kExtHandle, &extHandles_);
  if (!h)
    return;
  ext_foreign_toplevel_list_v1_send_toplevel(list, h);
  ext_foreign_toplevel_handle_v1_send_identifier(h, identifier_.c_str());
  if (!title_.empty())
    ext_foreign_toplevel_handle_v1_send_title(h, title_.c_str());
  if (!appId_.empty())
    ext_foreign_toplevel_handle_v1_send_app_id(h, appId_.c_str());
  if (done)
    ext_foreign_toplevel_handle_v1_send_done(h);
}

void ForeignToplevel::announce(wl_resource *manager, bool done) {
  wl_resource *h = ForeignToplevelProtocol::handle(
      *this, manager, &zwlr_foreign_toplevel_handle_v1_interface,
      &ForeignToplevelProtocol::kWlrHandle, &wlrHandles_);
  if (!h)
    return;
  zwlr_foreign_toplevel_manager_v1_send_toplevel(manager, h);
  if (!title_.empty())
    zwlr_foreign_toplevel_handle_v1_send_title(h, title_.c_str());
  if (!appId_.empty())
    zwlr_foreign_toplevel_handle_v1_send_app_id(h, appId_.c_str());
  for (const auto &on : outputs_)
    for (wl_resource *output : on->output->resources(wl_resource_get_client(h)))
      zwlr_foreign_toplevel_handle_v1_send_output_enter(h, output);
  sendState(h);
  if (done)
    zwlr_foreign_toplevel_handle_v1_send_done(h);
}

wl_resource *ForeignToplevel::handleFor(wl_resource *manager) const {
  // The client's newest handle: the one `manager` just got.
  wl_resource *h;
  wl_resource_for_each(h, const_cast<wl_list *>(&wlrHandles_)) {
    if (wl_resource_get_client(h) == wl_resource_get_client(manager))
      return h;
  }
  return nullptr;
}

void ForeignToplevel::sendState(wl_resource *handle) const {
  wl_array states;
  wl_array_init(&states);
  auto add = [&](StateBit bit, std::uint32_t value) {
    if (!(state_ & bit))
      return;
    *static_cast<std::uint32_t *>(wl_array_add(&states, sizeof value)) = value;
  };
  add(Maximized, ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MAXIMIZED);
  add(Minimized, ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED);
  add(Activated, ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED);
  if (wl_resource_get_version(handle) >= 2)
    add(Fullscreen, ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_FULLSCREEN);
  zwlr_foreign_toplevel_handle_v1_send_state(handle, &states);
  wl_array_release(&states);
}

void ForeignToplevel::scheduleDone() {
  if (done_ || !owner_)
    return;
  done_ = wl_event_loop_add_idle(
      wl_display_get_event_loop(owner_->display_.native()),
      [](void *data) {
        auto *self = static_cast<ForeignToplevel *>(data);
        self->done_ = nullptr;
        wl_resource *r;
        wl_resource_for_each(r, &self->extHandles_) {
          ext_foreign_toplevel_handle_v1_send_done(r);
        }
        wl_resource_for_each(r, &self->wlrHandles_) {
          zwlr_foreign_toplevel_handle_v1_send_done(r);
        }
      },
      this);
}

void ForeignToplevel::setTitle(std::string title) {
  if (title == title_)
    return;
  title_ = std::move(title);
  wl_resource *r;
  wl_resource_for_each(r, &extHandles_) {
    ext_foreign_toplevel_handle_v1_send_title(r, title_.c_str());
  }
  wl_resource_for_each(r, &wlrHandles_) {
    zwlr_foreign_toplevel_handle_v1_send_title(r, title_.c_str());
  }
  scheduleDone();
}

void ForeignToplevel::setAppId(std::string appId) {
  if (appId == appId_)
    return;
  appId_ = std::move(appId);
  wl_resource *r;
  wl_resource_for_each(r, &extHandles_) {
    ext_foreign_toplevel_handle_v1_send_app_id(r, appId_.c_str());
  }
  wl_resource_for_each(r, &wlrHandles_) {
    zwlr_foreign_toplevel_handle_v1_send_app_id(r, appId_.c_str());
  }
  scheduleDone();
}

void ForeignToplevel::setState(StateBit bit, bool on) {
  const std::uint32_t state = on ? state_ | bit : state_ & ~bit;
  if (state == state_)
    return;
  state_ = state;
  wl_resource *r;
  wl_resource_for_each(r, &wlrHandles_) { sendState(r); }
  scheduleDone();
}

void ForeignToplevel::outputEnter(OutputGlobal &output) {
  if (std::ranges::any_of(
          outputs_, [&](const auto &on) { return on->output == &output; }))
    return;
  auto on = std::make_unique<OnOutput>();
  on->output = &output;
  on->bound = output.bound.connect([this](wl_resource *resource) {
    wl_client *client = wl_resource_get_client(resource);
    forClient(&wlrHandles_, client, [&](wl_resource *h) {
      zwlr_foreign_toplevel_handle_v1_send_output_enter(h, resource);
    });
    scheduleDone();
  });
  on->destroying =
      output.destroying.connect([this, &output] { outputLeave(output); });
  outputs_.push_back(std::move(on));
  wl_resource *h;
  wl_resource_for_each(h, &wlrHandles_) {
    for (wl_resource *o : output.resources(wl_resource_get_client(h)))
      zwlr_foreign_toplevel_handle_v1_send_output_enter(h, o);
  }
  scheduleDone();
}

void ForeignToplevel::outputLeave(OutputGlobal &output) {
  const auto it = std::ranges::find_if(
      outputs_, [&](const auto &on) { return on->output == &output; });
  if (it == outputs_.end())
    return;
  wl_resource *h;
  wl_resource_for_each(h, &wlrHandles_) {
    for (wl_resource *o : output.resources(wl_resource_get_client(h)))
      zwlr_foreign_toplevel_handle_v1_send_output_leave(h, o);
  }
  outputs_.erase(it);
  scheduleDone();
}

void ForeignToplevel::setParent(ForeignToplevel *parent) {
  if (parent == parent_)
    return;
  parent_ = parent;
  wl_resource *h;
  wl_resource_for_each(h, &wlrHandles_) {
    if (wl_resource_get_version(h) < 3)
      continue;
    wl_resource *p = nullptr;
    if (parent)
      forClient(&parent->wlrHandles_, wl_resource_get_client(h),
                [&](wl_resource *ph) { p = p ? p : ph; });
    zwlr_foreign_toplevel_handle_v1_send_parent(h, p);
  }
  scheduleDone();
}

std::unique_ptr<ForeignToplevels> ForeignToplevels::create(Display &display) {
  std::unique_ptr<ForeignToplevels> self(new ForeignToplevels(display));
  wl_list_init(&self->extLists_);
  wl_list_init(&self->wlrManagers_);
  self->extGlobal_ = wl_global_create(
      display.native(), &ext_foreign_toplevel_list_v1_interface, 1, self.get(),
      ForeignToplevelProtocol::bind<true>);
  self->wlrGlobal_ = wl_global_create(
      display.native(), &zwlr_foreign_toplevel_manager_v1_interface, 3,
      self.get(), ForeignToplevelProtocol::bind<false>);
  return self->extGlobal_ && self->wlrGlobal_ ? std::move(self) : nullptr;
}

ForeignToplevels::~ForeignToplevels() {
  for (ForeignToplevel *t : toplevels_) {
    if (t->done_) {
      wl_event_source_remove(t->done_);
      t->done_ = nullptr;
    }
    t->owner_ = nullptr;
  }
  detach(&extLists_);
  detach(&wlrManagers_);
  if (extGlobal_)
    wl_global_destroy(extGlobal_);
  if (wlrGlobal_)
    wl_global_destroy(wlrGlobal_);
}

std::unique_ptr<ForeignToplevel> ForeignToplevels::add() {
  char id[32];
  std::snprintf(id, sizeof id, "kwx-%llu",
                static_cast<unsigned long long>(++nextId_));
  return std::unique_ptr<ForeignToplevel>(new ForeignToplevel(*this, id));
}

} // namespace kwx::wayland
