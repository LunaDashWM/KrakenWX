#include "krakenwx/wayland/server/protocols/SecurityContext.hpp"

#include "wayland/Resources.hpp"

#include "security-context-v1-protocol.h"

#include <sys/socket.h>

#include <algorithm>
#include <optional>
#include <unordered_map>

namespace kwx::wayland {

namespace {

// Contexts of connected clients, dropped with them.
struct Tag {
  wl_listener destroyed;
  std::shared_ptr<const SecurityContext> context;
};
std::unordered_map<const wl_client *, Tag *> tags;

void tag(wl_client *client, std::shared_ptr<const SecurityContext> context) {
  auto *t = new Tag{{}, std::move(context)};
  t->destroyed.notify = [](wl_listener *listener, void *data) {
    Tag *dead = wl_container_of(listener, dead, destroyed);
    tags.erase(static_cast<wl_client *>(data));
    wl_list_remove(&dead->destroyed.link);
    delete dead;
  };
  wl_client_add_destroy_listener(client, &t->destroyed);
  tags[client] = t;
}

// A security context before its commit.
struct Pending {
  SecurityContextManager *manager;
  UniqueFd listen;
  UniqueFd close;
  SecurityContext context;
  bool committed = false;
};

Pending *pending(wl_resource *resource) {
  return static_cast<Pending *>(wl_resource_get_user_data(resource));
}

} // namespace

// Accepts clients until the sandbox closes its end of `close`.
struct SecurityContextManager::Listener {
  UniqueFd listen;
  UniqueFd close;
  std::shared_ptr<const SecurityContext> context;
  std::unique_ptr<EventLoop::Source> accepting;
  std::unique_ptr<EventLoop::Source> closing;
};

const SecurityContext *SecurityContextManager::of(const wl_client *client) {
  const auto it = tags.find(client);
  return it == tags.end() ? nullptr : it->second->context.get();
}

struct SecurityContextProtocol {
  static void set(wl_resource *resource, std::string SecurityContext::*field,
                  const char *value) {
    Pending *p = pending(resource);
    if (p->committed) {
      wl_resource_post_error(resource,
                             WP_SECURITY_CONTEXT_V1_ERROR_ALREADY_USED,
                             "the context is committed");
    } else if (!(p->context.*field).empty()) {
      wl_resource_post_error(resource, WP_SECURITY_CONTEXT_V1_ERROR_ALREADY_SET,
                             "the field is set");
    } else if (!*value) {
      wl_resource_post_error(resource,
                             WP_SECURITY_CONTEXT_V1_ERROR_INVALID_METADATA,
                             "empty metadata");
    } else {
      p->context.*field = value;
    }
  }

  static void listen(SecurityContextManager &manager, Pending &p) {
    auto listener = std::make_unique<SecurityContextManager::Listener>();
    listener->listen = std::move(p.listen);
    listener->close = std::move(p.close);
    listener->context = std::make_shared<SecurityContext>(p.context);
    auto *raw = listener.get();
    Display &display = manager.display_;
    listener->accepting = display.loop().watch(
        raw->listen.get(), EventLoop::Readable, [raw, &display](std::uint32_t) {
          UniqueFd fd(accept4(raw->listen.get(), nullptr, nullptr,
                              SOCK_CLOEXEC | SOCK_NONBLOCK));
          if (!fd)
            return;
          if (wl_client *client = display.addClient(std::move(fd)))
            tag(client, raw->context);
        });
    listener->closing = display.loop().watch(
        raw->close.get(), 0, [raw, &manager](std::uint32_t) {
          std::erase_if(manager.listeners_,
                        [raw](const auto &l) { return l.get() == raw; });
        });
    manager.listeners_.push_back(std::move(listener));
  }

  static constexpr struct wp_security_context_v1_interface kContext = {
      .destroy = destroyResource,
      .set_sandbox_engine =
          [](wl_client *, wl_resource *resource, const char *name) {
            set(resource, &SecurityContext::sandboxEngine, name);
          },
      .set_app_id =
          [](wl_client *, wl_resource *resource, const char *id) {
            set(resource, &SecurityContext::appId, id);
          },
      .set_instance_id =
          [](wl_client *, wl_resource *resource, const char *id) {
            set(resource, &SecurityContext::instanceId, id);
          },
      .commit =
          [](wl_client *, wl_resource *resource) {
            Pending *p = pending(resource);
            if (p->committed) {
              wl_resource_post_error(resource,
                                     WP_SECURITY_CONTEXT_V1_ERROR_ALREADY_USED,
                                     "the context is committed");
              return;
            }
            p->committed = true;
            if (p->manager)
              listen(*p->manager, *p);
          },
  };

  static constexpr struct wp_security_context_manager_v1_interface kManager = {
      .destroy = destroyResource,
      .create_listener =
          [](wl_client *client, wl_resource *resource, std::uint32_t id,
             std::int32_t listenFd, std::int32_t closeFd) {
            UniqueFd listen(listenFd), close(closeFd);
            if (SecurityContextManager::of(client)) {
              wl_resource_post_error(
                  resource, WP_SECURITY_CONTEXT_MANAGER_V1_ERROR_NESTED,
                  "a sandboxed client cannot make security contexts");
              return;
            }
            int accepting = 0;
            socklen_t size = sizeof accepting;
            if (getsockopt(listen.get(), SOL_SOCKET, SO_ACCEPTCONN, &accepting,
                           &size) != 0 ||
                !accepting) {
              wl_resource_post_error(
                  resource,
                  WP_SECURITY_CONTEXT_MANAGER_V1_ERROR_INVALID_LISTEN_FD,
                  "not a listening socket");
              return;
            }
            wl_resource *r =
                wl_resource_create(client, &wp_security_context_v1_interface,
                                   wl_resource_get_version(resource), id);
            if (!r) {
              wl_client_post_no_memory(client);
              return;
            }
            auto *manager = static_cast<SecurityContextManager *>(
                wl_resource_get_user_data(resource));
            wl_resource_set_implementation(
                r, &kContext,
                new Pending{manager, std::move(listen), std::move(close), {}},
                [](wl_resource *res) {
                  unlink(res);
                  delete pending(res);
                });
            if (manager)
              wl_list_insert(&manager->contexts_, wl_resource_get_link(r));
            else
              wl_list_init(wl_resource_get_link(r));
          },
  };
};

SecurityContextManager::SecurityContextManager(Display &display)
    : display_(display) {}

std::unique_ptr<SecurityContextManager>
SecurityContextManager::create(Display &display) {
  std::unique_ptr<SecurityContextManager> self(
      new SecurityContextManager(display));
  wl_list_init(&self->resources_);
  wl_list_init(&self->contexts_);
  self->global_ = wl_global_create(
      display.native(), &wp_security_context_manager_v1_interface, 1,
      self.get(),
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        wl_resource *resource = wl_resource_create(
            client, &wp_security_context_manager_v1_interface,
            static_cast<int>(version), id);
        if (!resource) {
          wl_client_post_no_memory(client);
          return;
        }
        wl_resource_set_implementation(
            resource, &SecurityContextProtocol::kManager, data, unlink);
        wl_list_insert(&static_cast<SecurityContextManager *>(data)->resources_,
                       wl_resource_get_link(resource));
      });
  return self->global_ ? std::move(self) : nullptr;
}

SecurityContextManager::~SecurityContextManager() {
  detach(&resources_);
  wl_resource *resource, *next;
  wl_resource_for_each_safe(resource, next, &contexts_) {
    pending(resource)->manager = nullptr;
    wl_list_remove(wl_resource_get_link(resource));
    wl_list_init(wl_resource_get_link(resource));
  }
  wl_global_destroy(global_);
}

} // namespace kwx::wayland
