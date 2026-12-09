#include "krakenwx/wayland/server/OutputGlobal.hpp"

#include "wayland/Resources.hpp"

#include <wayland-server-protocol.h>

#include <cmath>

namespace kwx::wayland {

namespace {

constexpr std::uint32_t kVersion = 4;
// How long a removed global stays for clients that are binding it.
constexpr int kRemovalDelayMs = 5000;

const struct wl_output_interface kOutput = {
    .release = [](wl_client *,
                  wl_resource *resource) { wl_resource_destroy(resource); },
};

} // namespace

struct OutputProtocol {
  static void bind(wl_client *client, void *data, std::uint32_t version,
                   std::uint32_t id) {
    auto *self = static_cast<OutputGlobal *>(data);
    wl_resource *resource = wl_resource_create(client, &wl_output_interface,
                                               static_cast<int>(version), id);
    if (!resource) {
      wl_client_post_no_memory(client);
      return;
    }
    wl_resource_set_implementation(resource, &kOutput, self, unlink);
    // Bound while being removed: an inert output.
    if (!self) {
      wl_list_init(wl_resource_get_link(resource));
      return;
    }
    wl_list_insert(&self->resources_, wl_resource_get_link(resource));
    self->send(resource, nullptr);
    self->bound.emit(resource);
    self->sendDone(resource);
  }
};

namespace {
// Every output global, for showing().
std::vector<OutputGlobal *> &globals() {
  static std::vector<OutputGlobal *> all;
  return all;
}
} // namespace

OutputGlobal::OutputGlobal(wl_display *display, OutputInfo info)
    : display_(display), info_(std::move(info)) {
  wl_list_init(&resources_);
  globals().push_back(this);
}

OutputGlobal *OutputGlobal::showing(const scene::Output &output) {
  for (OutputGlobal *global : globals())
    if (global->sceneOutput_ == &output)
      return global;
  return nullptr;
}

std::unique_ptr<OutputGlobal> OutputGlobal::create(Display &display,
                                                   OutputInfo info) {
  std::unique_ptr<OutputGlobal> output(
      new OutputGlobal(display.native(), std::move(info)));
  output->global_ =
      wl_global_create(display.native(), &wl_output_interface, kVersion,
                       output.get(), OutputProtocol::bind);
  return output->global_ ? std::move(output) : nullptr;
}

OutputGlobal *OutputGlobal::from(wl_resource *resource) {
  return static_cast<OutputGlobal *>(wl_resource_get_user_data(resource));
}

OutputGlobal::~OutputGlobal() {
  destroying.emit();
  std::erase(globals(), this);
  detach(&resources_);
  // Clients may still bind it until they see the removal.
  wl_global_remove(global_);
  wl_global_set_user_data(global_, nullptr);
  // Freed by its timer, or with the display when that goes first.
  struct Removal {
    wl_global *global;
    wl_event_source *timer = nullptr;
    wl_listener displayDestroyed{};

    void free() {
      wl_list_remove(&displayDestroyed.link);
      wl_event_source_remove(timer);
      delete this;
    }
  };
  auto *removal = new Removal{global_};
  removal->timer = wl_event_loop_add_timer(
      wl_display_get_event_loop(display_),
      [](void *data) {
        auto *r = static_cast<Removal *>(data);
        wl_global_destroy(r->global);
        r->free();
        return 0;
      },
      removal);
  if (!removal->timer) {
    wl_global_destroy(global_);
    delete removal;
    return;
  }
  removal->displayDestroyed.notify = [](wl_listener *listener, void *) {
    Removal *r = wl_container_of(listener, r, displayDestroyed);
    r->free();
  };
  wl_display_add_destroy_listener(display_, &removal->displayDestroyed);
  wl_event_source_timer_update(removal->timer, kRemovalDelayMs);
}

void OutputGlobal::send(wl_resource *resource,
                        const OutputInfo *previous) const {
  const OutputInfo &i = info_;
  const int version = wl_resource_get_version(resource);
  auto differs = [&](auto member) {
    return !previous || previous->*member != i.*member;
  };
  if (differs(&OutputInfo::x) || differs(&OutputInfo::y) ||
      differs(&OutputInfo::physicalWidth) ||
      differs(&OutputInfo::physicalHeight) || differs(&OutputInfo::make) ||
      differs(&OutputInfo::model) || differs(&OutputInfo::transform))
    wl_output_send_geometry(resource, i.x, i.y, i.physicalWidth,
                            i.physicalHeight, WL_OUTPUT_SUBPIXEL_UNKNOWN,
                            i.make.c_str(), i.model.c_str(),
                            static_cast<std::int32_t>(i.transform));
  if (differs(&OutputInfo::mode))
    wl_output_send_mode(resource,
                        WL_OUTPUT_MODE_CURRENT |
                            (i.mode.preferred ? WL_OUTPUT_MODE_PREFERRED : 0),
                        i.mode.width, i.mode.height, i.mode.refresh);
  if (version >= WL_OUTPUT_SCALE_SINCE_VERSION && differs(&OutputInfo::scale))
    wl_output_send_scale(resource,
                         static_cast<std::int32_t>(std::ceil(i.scale)));
  if (version >= WL_OUTPUT_NAME_SINCE_VERSION && !previous)
    wl_output_send_name(resource, i.name.c_str());
  if (version >= WL_OUTPUT_DESCRIPTION_SINCE_VERSION &&
      differs(&OutputInfo::description))
    wl_output_send_description(resource, i.description.c_str());
}

void OutputGlobal::sendDone(wl_resource *resource) const {
  if (wl_resource_get_version(resource) >= WL_OUTPUT_DONE_SINCE_VERSION)
    wl_output_send_done(resource);
}

void OutputGlobal::update(OutputInfo info) {
  if (info == info_)
    return;
  const OutputInfo previous = std::exchange(info_, std::move(info));
  wl_resource *resource;
  wl_resource_for_each(resource, &resources_) send(resource, &previous);
  changed.emit();
  wl_resource_for_each(resource, &resources_) sendDone(resource);
}

std::vector<wl_resource *> OutputGlobal::resources(wl_client *client) const {
  std::vector<wl_resource *> found;
  wl_resource *resource;
  wl_list *list = const_cast<wl_list *>(&resources_);
  wl_resource_for_each(resource, list) if (wl_resource_get_client(resource) ==
                                           client) found.push_back(resource);
  return found;
}

} // namespace kwx::wayland
