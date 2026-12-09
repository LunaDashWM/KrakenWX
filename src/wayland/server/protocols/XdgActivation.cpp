#include "krakenwx/wayland/server/protocols/XdgActivation.hpp"

#include "wayland/Resources.hpp"

#include "krakenwx/wayland/seat/Seat.hpp"
#include "krakenwx/wayland/server/Surface.hpp"

#include "xdg-activation-v1-protocol.h"

#include <sys/random.h>

#include <array>
#include <cstdio>

namespace kwx::wayland {

namespace {

// A token being built by its client.
struct Pending {
  explicit Pending(XdgActivation *a) : activation(a) {}
  XdgActivation *activation;
  Seat *seat = nullptr;
  std::uint32_t serial = 0;
  std::string appId;
  Surface *surface = nullptr;
  Signal<>::Connection surfaceDestroying;
  Signal<>::Connection seatDestroying;
  bool committed = false;
};

std::string randomToken() {
  std::array<unsigned char, 16> bytes{};
  if (getrandom(bytes.data(), bytes.size(), 0) !=
      static_cast<ssize_t>(bytes.size()))
    return {};
  std::string text(bytes.size() * 2, '\0');
  for (std::size_t i = 0; i < bytes.size(); ++i)
    std::snprintf(&text[i * 2], 3, "%02x", bytes[i]);
  return text;
}

} // namespace

struct XdgActivationProtocol {
  static Pending *pending(wl_resource *resource) {
    return static_cast<Pending *>(wl_resource_get_user_data(resource));
  }

  // Requests after commit are an error.
  static Pending *open(wl_resource *resource) {
    Pending *p = pending(resource);
    if (p->committed) {
      wl_resource_post_error(resource,
                             XDG_ACTIVATION_TOKEN_V1_ERROR_ALREADY_USED,
                             "the token was committed");
      return nullptr;
    }
    return p;
  }

  static constexpr struct xdg_activation_token_v1_interface kToken = {
      .set_serial =
          [](wl_client *, wl_resource *resource, std::uint32_t serial,
             wl_resource *seat) {
            if (Pending *p = open(resource)) {
              p->serial = serial;
              p->seat = Seat::from(seat);
              p->seatDestroying = p->seat ? p->seat->destroying.connect([p] {
                p->seat = nullptr;
                p->seatDestroying.disconnect();
              })
                                          : Signal<>::Connection();
            }
          },
      .set_app_id =
          [](wl_client *, wl_resource *resource, const char *appId) {
            if (Pending *p = open(resource))
              p->appId = appId;
          },
      .set_surface =
          [](wl_client *, wl_resource *resource, wl_resource *surface) {
            if (Pending *p = open(resource)) {
              p->surface = Surface::from(surface);
              p->surfaceDestroying = p->surface->destroying.connect([p] {
                p->surface = nullptr;
                p->surfaceDestroying.disconnect();
              });
            }
          },
      .commit =
          [](wl_client *client, wl_resource *resource) {
            Pending *p = open(resource);
            if (!p)
              return;
            p->committed = true;
            std::string token;
            if (p->activation) {
              ActivationToken t;
              t.client = client;
              t.appId = p->appId;
              t.surface = p->surface;
              t.fromInput =
                  p->seat && p->seat->validatePressSerial(client, p->serial);
              token = p->activation->add(std::move(t));
            }
            // An unusable token still answers, so the client goes on.
            xdg_activation_token_v1_send_done(
                resource, token.empty() ? "invalid" : token.c_str());
          },
      .destroy = destroyResource,
  };

  static constexpr struct xdg_activation_v1_interface kActivation = {
      .destroy = destroyResource,
      .get_activation_token =
          [](wl_client *client, wl_resource *resource, std::uint32_t id) {
            wl_resource *token =
                wl_resource_create(client, &xdg_activation_token_v1_interface,
                                   wl_resource_get_version(resource), id);
            if (!token) {
              wl_client_post_no_memory(client);
              return;
            }
            wl_resource_set_implementation(
                token, &kToken,
                new Pending(static_cast<XdgActivation *>(
                    wl_resource_get_user_data(resource))),
                [](wl_resource *r) { delete pending(r); });
          },
      .activate =
          [](wl_client *, wl_resource *resource, const char *token,
             wl_resource *surfaceResource) {
            auto *self = static_cast<XdgActivation *>(
                wl_resource_get_user_data(resource));
            if (!self)
              return;
            const auto it = self->tokens_.find(token);
            if (it == self->tokens_.end())
              return;
            const ActivationToken t = std::move(it->second);
            self->tokens_.erase(it);
            if (std::chrono::steady_clock::now() - t.created > self->timeout)
              return;
            self->requestActivate.emit({t, *Surface::from(surfaceResource)});
          },
  };
};

XdgActivation::XdgActivation(wl_display *display) {
  wl_list_init(&resources_);
  global_ = wl_global_create(
      display, &xdg_activation_v1_interface, 1, this,
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        wl_resource *resource =
            wl_resource_create(client, &xdg_activation_v1_interface,
                               static_cast<int>(version), id);
        if (!resource) {
          wl_client_post_no_memory(client);
          return;
        }
        wl_resource_set_implementation(
            resource, &XdgActivationProtocol::kActivation, data, unlink);
        wl_list_insert(&static_cast<XdgActivation *>(data)->resources_,
                       wl_resource_get_link(resource));
      });
}

std::unique_ptr<XdgActivation> XdgActivation::create(Display &display) {
  std::unique_ptr<XdgActivation> activation(
      new XdgActivation(display.native()));
  return activation->global_ ? std::move(activation) : nullptr;
}

XdgActivation::~XdgActivation() {
  detach(&resources_);
  wl_global_destroy(global_);
}

std::string XdgActivation::add(ActivationToken token) {
  const auto now = std::chrono::steady_clock::now();
  std::erase_if(
      tokens_, [&](const auto &t) { return now - t.second.created > timeout; });
  std::string text = randomToken();
  if (text.empty())
    return text;
  token.created = now;
  tokens_.emplace(text, std::move(token));
  return text;
}

std::string XdgActivation::createToken(std::string appId) {
  ActivationToken token;
  token.appId = std::move(appId);
  token.fromInput = true;
  return add(std::move(token));
}

} // namespace kwx::wayland
