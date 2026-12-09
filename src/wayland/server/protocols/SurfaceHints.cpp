#include "krakenwx/wayland/server/protocols/SurfaceHints.hpp"

#include "wayland/Resources.hpp"
#include "wayland/server/protocols/SurfaceExtension.hpp"

#include "alpha-modifier-v1-protocol.h"
#include "content-type-v1-protocol.h"
#include "tearing-control-v1-protocol.h"

#include <limits>

namespace kwx::wayland {

namespace {

using S = SurfaceState;

// A hint object: its destruction resets the field at the next commit.
template <typename Self, S::Field F> struct Hint : SurfaceExtension<Self> {
  Hint(Surface &surface, wl_resource *resource)
      : SurfaceExtension<Self>(surface, resource) {}
  ~Hint() {
    if (Surface *surface = this->surface_) {
      Self::reset(surface->pending());
      surface->pending().fields |= F;
    }
  }
  friend SurfaceExtension<Self>;
};

struct Alpha : Hint<Alpha, S::AlphaField> {
  using Hint::Hint;
  static void reset(S &state) { state.alpha = 1; }
};

struct Tearing : Hint<Tearing, S::TearingField> {
  using Hint::Hint;
  static void reset(S &state) { state.tearing = false; }
};

struct Content : Hint<Content, S::ContentTypeField> {
  using Hint::Hint;
  static void reset(S &state) { state.contentType = S::ContentType::None; }
};

const struct wp_alpha_modifier_surface_v1_interface kAlpha = {
    .destroy = destroyResource,
    .set_multiplier =
        [](wl_client *, wl_resource *resource, std::uint32_t factor) {
          Alpha *alpha = Alpha::from(resource);
          if (!alpha->surface()) {
            wl_resource_post_error(
                resource, WP_ALPHA_MODIFIER_SURFACE_V1_ERROR_NO_SURFACE,
                "the surface is gone");
            return;
          }
          S &pending = alpha->surface()->pending();
          pending.alpha =
              static_cast<float>(static_cast<double>(factor) /
                                 std::numeric_limits<std::uint32_t>::max());
          pending.fields |= S::AlphaField;
        },
};

const struct wp_alpha_modifier_v1_interface kAlphaManager = {
    .destroy = destroyResource,
    .get_surface =
        [](wl_client *client, wl_resource *resource, std::uint32_t id,
           wl_resource *surface) {
          Alpha::create(client, resource,
                        &wp_alpha_modifier_surface_v1_interface, &kAlpha, id,
                        surface,
                        WP_ALPHA_MODIFIER_V1_ERROR_ALREADY_CONSTRUCTED);
        },
};

const struct wp_tearing_control_v1_interface kTearing = {
    .set_presentation_hint =
        [](wl_client *, wl_resource *resource, std::uint32_t hint) {
          Tearing *tearing = Tearing::from(resource);
          if (!tearing->surface())
            return;
          S &pending = tearing->surface()->pending();
          pending.tearing =
              hint == WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC;
          pending.fields |= S::TearingField;
        },
    .destroy = destroyResource,
};

const struct wp_tearing_control_manager_v1_interface kTearingManager = {
    .destroy = destroyResource,
    .get_tearing_control =
        [](wl_client *client, wl_resource *resource, std::uint32_t id,
           wl_resource *surface) {
          Tearing::create(
              client, resource, &wp_tearing_control_v1_interface, &kTearing, id,
              surface,
              WP_TEARING_CONTROL_MANAGER_V1_ERROR_TEARING_CONTROL_EXISTS);
        },
};

const struct wp_content_type_v1_interface kContent = {
    .destroy = destroyResource,
    .set_content_type =
        [](wl_client *, wl_resource *resource, std::uint32_t type) {
          Content *content = Content::from(resource);
          if (!content->surface() || type > WP_CONTENT_TYPE_V1_TYPE_GAME)
            return;
          S &pending = content->surface()->pending();
          pending.contentType = static_cast<S::ContentType>(type);
          pending.fields |= S::ContentTypeField;
        },
};

const struct wp_content_type_manager_v1_interface kContentManager = {
    .destroy = destroyResource,
    .get_surface_content_type =
        [](wl_client *client, wl_resource *resource, std::uint32_t id,
           wl_resource *surface) {
          Content::create(client, resource, &wp_content_type_v1_interface,
                          &kContent, id, surface,
                          WP_CONTENT_TYPE_MANAGER_V1_ERROR_ALREADY_CONSTRUCTED);
        },
};

constexpr GlobalImpl kAlphaGlobal{&wp_alpha_modifier_v1_interface,
                                  &kAlphaManager};
constexpr GlobalImpl kTearingGlobal{&wp_tearing_control_manager_v1_interface,
                                    &kTearingManager};
constexpr GlobalImpl kContentGlobal{&wp_content_type_manager_v1_interface,
                                    &kContentManager};

} // namespace

std::unique_ptr<AlphaModifier> AlphaModifier::create(Display &display) {
  std::unique_ptr<AlphaModifier> self(new AlphaModifier);
  self->global_ = createGlobal(display, kAlphaGlobal, 1);
  return self->global_ ? std::move(self) : nullptr;
}
AlphaModifier::~AlphaModifier() { wl_global_destroy(global_); }

std::unique_ptr<TearingControlManager>
TearingControlManager::create(Display &display) {
  std::unique_ptr<TearingControlManager> self(new TearingControlManager);
  self->global_ = createGlobal(display, kTearingGlobal, 1);
  return self->global_ ? std::move(self) : nullptr;
}
TearingControlManager::~TearingControlManager() { wl_global_destroy(global_); }

std::unique_ptr<ContentTypeManager>
ContentTypeManager::create(Display &display) {
  std::unique_ptr<ContentTypeManager> self(new ContentTypeManager);
  self->global_ = createGlobal(display, kContentGlobal, 1);
  return self->global_ ? std::move(self) : nullptr;
}
ContentTypeManager::~ContentTypeManager() { wl_global_destroy(global_); }

} // namespace kwx::wayland
