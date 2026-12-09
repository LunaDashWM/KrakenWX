#pragma once

#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/wayland/server/Display.hpp"

#include <wayland-server-core.h>

#include <memory>
#include <string>
#include <vector>

namespace kwx::wayland {

// What a sandbox (flatpak...) says about the clients it lets connect.
struct SecurityContext {
  std::string sandboxEngine;
  std::string appId;
  std::string instanceId;
};

// wp_security_context_manager_v1: a sandbox hands over a listening socket;
// clients connecting there carry its SecurityContext. Pair it with
// Display::setGlobalFilter to hide privileged globals from them.
class SecurityContextManager {
public:
  static std::unique_ptr<SecurityContextManager> create(Display &display);
  ~SecurityContextManager();
  SecurityContextManager(const SecurityContextManager &) = delete;
  SecurityContextManager &operator=(const SecurityContextManager &) = delete;

  // nullptr for a client that did not connect through a sandbox's socket.
  static const SecurityContext *of(const wl_client *client);

private:
  friend struct SecurityContextProtocol;
  explicit SecurityContextManager(Display &display);
  struct Listener;

  Display &display_;
  wl_global *global_ = nullptr;
  wl_list resources_;
  // Security contexts not committed yet.
  wl_list contexts_;
  std::vector<std::unique_ptr<Listener>> listeners_;
};

} // namespace kwx::wayland
