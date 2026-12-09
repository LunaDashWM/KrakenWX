#pragma once

#include <wayland-server-core.h>

namespace kwx::wayland {

// Destructor requests.
inline void destroyResource(wl_client *, wl_resource *resource) {
  wl_resource_destroy(resource);
}

// Destroy handler of resources kept in a wl_list through their link.
inline void unlink(wl_resource *resource) {
  wl_list_remove(wl_resource_get_link(resource));
}

// Unlinks resources and drops their user data, so their requests do nothing.
inline void detach(wl_list *list) {
  wl_resource *resource, *next;
  wl_resource_for_each_safe(resource, next, list) {
    wl_resource_set_user_data(resource, nullptr);
    wl_list_remove(wl_resource_get_link(resource));
    wl_list_init(wl_resource_get_link(resource));
  }
}

template <typename F> void forClient(wl_list *list, wl_client *client, F f) {
  wl_resource *resource;
  wl_resource_for_each(resource, list) {
    if (wl_resource_get_client(resource) == client)
      f(resource);
  }
}

} // namespace kwx::wayland
