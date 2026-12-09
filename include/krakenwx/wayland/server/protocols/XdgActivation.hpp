#pragma once

#include "krakenwx/core/Signal.hpp"
#include "krakenwx/wayland/server/Display.hpp"

#include <wayland-server-core.h>

#include <chrono>
#include <memory>
#include <string>
#include <unordered_map>

namespace kwx::wayland {

class Seat;
class Surface;
struct XdgActivationProtocol;

// What an activation token was made from.
struct ActivationToken {
  // nullptr: the compositor made it (a launcher starting an app).
  wl_client *client = nullptr;
  std::string appId;
  // The surface the request came from, while it lives.
  Surface *surface = nullptr;
  // Made from a recent input press of its client (or by the compositor):
  // activating with it may take focus; without, ask for attention instead.
  bool fromInput = false;
  std::chrono::steady_clock::time_point created;
};

// xdg_activation_v1: one client hands focus to another (or a new window of
// its own) through a token.
class XdgActivation {
public:
  static std::unique_ptr<XdgActivation> create(Display &display);
  ~XdgActivation();
  XdgActivation(const XdgActivation &) = delete;
  XdgActivation &operator=(const XdgActivation &) = delete;

  // A token for a process the compositor starts (XDG_ACTIVATION_TOKEN).
  std::string createToken(std::string appId);
  // Tokens older than this are refused.
  std::chrono::milliseconds timeout{30000};

  struct Request {
    const ActivationToken &token;
    Surface &surface;
  };
  // A valid token was used once; it is gone after this.
  Signal<const Request &> requestActivate;

private:
  friend XdgActivationProtocol;
  explicit XdgActivation(wl_display *display);
  std::string add(ActivationToken token);

  wl_global *global_ = nullptr;
  wl_list resources_;
  std::unordered_map<std::string, ActivationToken> tokens_;
};

} // namespace kwx::wayland
