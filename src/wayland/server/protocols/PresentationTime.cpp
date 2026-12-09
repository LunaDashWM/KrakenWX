#include "krakenwx/wayland/server/protocols/PresentationTime.hpp"

#include "wayland/Resources.hpp"

#include "krakenwx/wayland/server/OutputGlobal.hpp"
#include "krakenwx/wayland/server/Surface.hpp"

#include "presentation-time-protocol.h"

#include <ctime>

namespace kwx::wayland {

namespace {

constexpr std::uint32_t kVersion = 2;

// Feedback resources, linked through wl_resource_get_link().
struct FeedbackList {
  wl_list list;
  FeedbackList() { wl_list_init(&list); }
  ~FeedbackList() { discard(); }
  FeedbackList(const FeedbackList &) = delete;
  FeedbackList &operator=(const FeedbackList &) = delete;

  bool empty() const { return wl_list_empty(&list); }
  void takeAll(FeedbackList &from) {
    wl_list_insert_list(list.prev, &from.list);
    wl_list_init(&from.list);
  }
  void discard() {
    wl_resource *feedback, *next;
    wl_resource_for_each_safe(feedback, next, &list) {
      wp_presentation_feedback_send_discarded(feedback);
      wl_resource_destroy(feedback);
    }
  }
};

} // namespace

struct PresentationTime::Tracked {
  // Requested, committed (not applied yet when cached), on screen next.
  FeedbackList pending;
  FeedbackList queued;
  FeedbackList current;
  Signal<const SurfaceState &, bool &>::Connection validating;
  Signal<>::Connection committed;
  Signal<OutputGlobal &>::Connection frameSubmitted;
  Signal<>::Connection destroying;
};

struct PresentationTime::Submitted {
  FeedbackList feedback;
  Signal<>::Connection destroying;
};

PresentationTime::Tracked &PresentationTime::track(Surface &surface) {
  auto &tracked = surfaces_[&surface];
  if (tracked)
    return *tracked;
  tracked = std::make_unique<Tracked>();
  Tracked *t = tracked.get();
  t->validating =
      surface.validating.connect([t](const SurfaceState &, bool &valid) {
        if (valid)
          t->queued.takeAll(t->pending);
      });
  // Content replaced before it was shown is never presented.
  t->committed = surface.committed.connect([t] {
    t->current.discard();
    t->current.takeAll(t->queued);
  });
  t->frameSubmitted = surface.frameSubmitted.connect(
      [this, &surface](OutputGlobal &output) { submitted(surface, output); });
  t->destroying = surface.destroying.connect(
      [this, key = &surface] { surfaces_.erase(key); });
  return *t;
}

struct PresentationProtocol {
  static constexpr struct wp_presentation_interface kPresentation = {
      .destroy = [](wl_client *,
                    wl_resource *resource) { wl_resource_destroy(resource); },
      .feedback =
          [](wl_client *client, wl_resource *resource,
             wl_resource *surfaceResource, std::uint32_t id) {
            auto *self = static_cast<PresentationTime *>(
                wl_resource_get_user_data(resource));
            wl_resource *feedback = wl_resource_create(
                client, &wp_presentation_feedback_interface, 1, id);
            if (!feedback) {
              wl_client_post_no_memory(client);
              return;
            }
            wl_resource_set_implementation(feedback, nullptr, nullptr, unlink);
            if (!self) {
              wl_list_init(wl_resource_get_link(feedback));
              wp_presentation_feedback_send_discarded(feedback);
              wl_resource_destroy(feedback);
              return;
            }
            PresentationTime::Tracked &tracked =
                self->track(*Surface::from(surfaceResource));
            wl_list_insert(tracked.pending.list.prev,
                           wl_resource_get_link(feedback));
          },
  };
};

std::unique_ptr<PresentationTime> PresentationTime::create(Display &display) {
  std::unique_ptr<PresentationTime> presentation(new PresentationTime);
  presentation->global_ = wl_global_create(
      display.native(), &wp_presentation_interface, kVersion,
      presentation.get(),
      [](wl_client *client, void *data, std::uint32_t version,
         std::uint32_t id) {
        wl_resource *resource = wl_resource_create(
            client, &wp_presentation_interface, static_cast<int>(version), id);
        if (!resource) {
          wl_client_post_no_memory(client);
          return;
        }
        wl_resource_set_implementation(
            resource, &PresentationProtocol::kPresentation, data, nullptr);
        wp_presentation_send_clock_id(resource, CLOCK_MONOTONIC);
      });
  return presentation->global_ ? std::move(presentation) : nullptr;
}

PresentationTime::~PresentationTime() {
  wl_global_set_user_data(global_, nullptr);
  wl_global_destroy(global_);
}

void PresentationTime::submitted(Surface &surface, OutputGlobal &output) {
  auto it = surfaces_.find(&surface);
  if (it == surfaces_.end() || it->second->current.empty())
    return;
  auto &submitted = outputs_[&output];
  if (!submitted) {
    submitted = std::make_unique<Submitted>();
    submitted->destroying = output.destroying.connect(
        [this, key = &output] { outputs_.erase(key); });
  }
  submitted->feedback.takeAll(it->second->current);
}

void PresentationTime::presented(OutputGlobal &output,
                                 const Presentation &presentation) {
  auto it = outputs_.find(&output);
  if (it == outputs_.end())
    return;
  FeedbackList &list = it->second->feedback;
  if (!presentation.presented) {
    list.discard();
    return;
  }
  const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                      presentation.when.time_since_epoch())
                      .count();
  const auto seconds = static_cast<std::uint64_t>(ns / 1'000'000'000);
  const auto nanoseconds = static_cast<std::uint32_t>(ns % 1'000'000'000);
  std::uint32_t flags = 0;
  if (presentation.vsync)
    flags |= WP_PRESENTATION_FEEDBACK_KIND_VSYNC;
  if (presentation.hardwareClock)
    flags |= WP_PRESENTATION_FEEDBACK_KIND_HW_CLOCK;
  if (presentation.hardwareCompletion)
    flags |= WP_PRESENTATION_FEEDBACK_KIND_HW_COMPLETION;
  if (presentation.zeroCopy)
    flags |= WP_PRESENTATION_FEEDBACK_KIND_ZERO_COPY;
  wl_resource *feedback, *next;
  wl_resource_for_each_safe(feedback, next, &list.list) {
    for (wl_resource *wlOutput :
         output.resources(wl_resource_get_client(feedback)))
      wp_presentation_feedback_send_sync_output(feedback, wlOutput);
    wp_presentation_feedback_send_presented(
        feedback, static_cast<std::uint32_t>(seconds >> 32),
        static_cast<std::uint32_t>(seconds), nanoseconds,
        static_cast<std::uint32_t>(presentation.refresh.count()),
        static_cast<std::uint32_t>(presentation.sequence >> 32),
        static_cast<std::uint32_t>(presentation.sequence), flags);
    wl_resource_destroy(feedback);
  }
}

} // namespace kwx::wayland
