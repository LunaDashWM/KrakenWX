#include "WaylandClient.hpp"

#include "krakenwx/wayland/seat/CursorShape.hpp"
#include "krakenwx/wayland/seat/Seat.hpp"
#include "krakenwx/wayland/server/OutputGlobal.hpp"
#include "krakenwx/wayland/server/protocols/ForeignToplevel.hpp"
#include "krakenwx/wayland/server/protocols/SecurityContext.hpp"
#include "krakenwx/wayland/server/protocols/Workspace.hpp"

#include "cursor-shape-v1-client-protocol.h"
#include "ext-foreign-toplevel-list-v1-client-protocol.h"
#include "ext-workspace-v1-client-protocol.h"
#include "security-context-v1-client-protocol.h"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"

#include <drm_fourcc.h>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <cstring>
#include <string>

using namespace kwx;
using namespace kwx::wayland;
using kwx::test::Client;

namespace {

struct Seen {
  std::uint32_t enterSerial = 0;
  std::string extId, extTitle, wlrTitle;
  int extDone = 0, wlrDone = 0, extClosed = 0, wlrClosed = 0;
  int outputEnters = 0;
  bool activated = false;
  ext_foreign_toplevel_handle_v1 *ext = nullptr;
  zwlr_foreign_toplevel_handle_v1 *wlr = nullptr;
  ext_workspace_group_handle_v1 *group = nullptr;
  ext_workspace_handle_v1 *workspace = nullptr;
  std::string workspaceName;
  std::uint32_t workspaceState = 0;
  int workspaceEnters = 0, workspaceRemoved = 0, managerDone = 0;
};

Seen *seen(void *data) { return static_cast<Seen *>(data); }

const wl_pointer_listener kPointer = {
    .enter = [](void *data, wl_pointer *, std::uint32_t serial, wl_surface *,
                wl_fixed_t, wl_fixed_t) { seen(data)->enterSerial = serial; },
    .leave = [](void *, wl_pointer *, std::uint32_t, wl_surface *) {},
    .motion = [](void *, wl_pointer *, std::uint32_t, wl_fixed_t,
                 wl_fixed_t) {},
    .button = [](void *, wl_pointer *, std::uint32_t, std::uint32_t,
                 std::uint32_t, std::uint32_t) {},
    .axis = [](void *, wl_pointer *, std::uint32_t, std::uint32_t,
               wl_fixed_t) {},
    .frame = [](void *, wl_pointer *) {},
    .axis_source = [](void *, wl_pointer *, std::uint32_t) {},
    .axis_stop = [](void *, wl_pointer *, std::uint32_t, std::uint32_t) {},
    .axis_discrete = [](void *, wl_pointer *, std::uint32_t, std::int32_t) {},
    .axis_value120 = [](void *, wl_pointer *, std::uint32_t, std::int32_t) {},
    .axis_relative_direction = [](void *, wl_pointer *, std::uint32_t,
                                  std::uint32_t) {},
#ifdef WL_POINTER_WARP_SINCE_VERSION
    .warp = [](void *, wl_pointer *, wl_fixed_t, wl_fixed_t) {},
#endif
};

const ext_foreign_toplevel_handle_v1_listener kExtHandle = {
    .closed = [](void *data,
                 ext_foreign_toplevel_handle_v1 *) { ++seen(data)->extClosed; },
    .done = [](void *data,
               ext_foreign_toplevel_handle_v1 *) { ++seen(data)->extDone; },
    .title = [](void *data, ext_foreign_toplevel_handle_v1 *,
                const char *title) { seen(data)->extTitle = title; },
    .app_id = [](void *, ext_foreign_toplevel_handle_v1 *, const char *) {},
    .identifier = [](void *data, ext_foreign_toplevel_handle_v1 *,
                     const char *id) { seen(data)->extId = id; },
};

const ext_foreign_toplevel_list_v1_listener kExtList = {
    .toplevel =
        [](void *data, ext_foreign_toplevel_list_v1 *,
           ext_foreign_toplevel_handle_v1 *handle) {
          seen(data)->ext = handle;
          ext_foreign_toplevel_handle_v1_add_listener(handle, &kExtHandle,
                                                      data);
        },
    .finished = [](void *, ext_foreign_toplevel_list_v1 *) {},
};

const zwlr_foreign_toplevel_handle_v1_listener kWlrHandle = {
    .title = [](void *data, zwlr_foreign_toplevel_handle_v1 *,
                const char *title) { seen(data)->wlrTitle = title; },
    .app_id = [](void *, zwlr_foreign_toplevel_handle_v1 *, const char *) {},
    .output_enter = [](void *data, zwlr_foreign_toplevel_handle_v1 *,
                       wl_output *) { ++seen(data)->outputEnters; },
    .output_leave = [](void *, zwlr_foreign_toplevel_handle_v1 *,
                       wl_output *) {},
    .state =
        [](void *data, zwlr_foreign_toplevel_handle_v1 *, wl_array *states) {
          seen(data)->activated = false;
          const auto *s = static_cast<const std::uint32_t *>(states->data);
          for (std::size_t i = 0; i < states->size / sizeof *s; ++i)
            if (s[i] == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED)
              seen(data)->activated = true;
        },
    .done = [](void *data,
               zwlr_foreign_toplevel_handle_v1 *) { ++seen(data)->wlrDone; },
    .closed =
        [](void *data, zwlr_foreign_toplevel_handle_v1 *) {
          ++seen(data)->wlrClosed;
        },
    .parent = [](void *, zwlr_foreign_toplevel_handle_v1 *,
                 zwlr_foreign_toplevel_handle_v1 *) {},
};

const zwlr_foreign_toplevel_manager_v1_listener kWlrManager = {
    .toplevel =
        [](void *data, zwlr_foreign_toplevel_manager_v1 *,
           zwlr_foreign_toplevel_handle_v1 *handle) {
          seen(data)->wlr = handle;
          zwlr_foreign_toplevel_handle_v1_add_listener(handle, &kWlrHandle,
                                                       data);
        },
    .finished = [](void *, zwlr_foreign_toplevel_manager_v1 *) {},
};

const ext_workspace_handle_v1_listener kWorkspace = {
    .id = [](void *, ext_workspace_handle_v1 *, const char *) {},
    .name = [](void *data, ext_workspace_handle_v1 *,
               const char *name) { seen(data)->workspaceName = name; },
    .coordinates = [](void *, ext_workspace_handle_v1 *, wl_array *) {},
    .state = [](void *data, ext_workspace_handle_v1 *,
                std::uint32_t state) { seen(data)->workspaceState = state; },
    .capabilities = [](void *, ext_workspace_handle_v1 *, std::uint32_t) {},
    .removed =
        [](void *data, ext_workspace_handle_v1 *) {
          ++seen(data)->workspaceRemoved;
        },
};

const ext_workspace_group_handle_v1_listener kGroup = {
    .capabilities = [](void *, ext_workspace_group_handle_v1 *,
                       std::uint32_t) {},
    .output_enter = [](void *, ext_workspace_group_handle_v1 *, wl_output *) {},
    .output_leave = [](void *, ext_workspace_group_handle_v1 *, wl_output *) {},
    .workspace_enter =
        [](void *data, ext_workspace_group_handle_v1 *,
           ext_workspace_handle_v1 *) { ++seen(data)->workspaceEnters; },
    .workspace_leave = [](void *, ext_workspace_group_handle_v1 *,
                          ext_workspace_handle_v1 *) {},
    .removed = [](void *, ext_workspace_group_handle_v1 *) {},
};

const ext_workspace_manager_v1_listener kWorkspaces = {
    .workspace_group =
        [](void *data, ext_workspace_manager_v1 *,
           ext_workspace_group_handle_v1 *group) {
          seen(data)->group = group;
          ext_workspace_group_handle_v1_add_listener(group, &kGroup, data);
        },
    .workspace =
        [](void *data, ext_workspace_manager_v1 *,
           ext_workspace_handle_v1 *workspace) {
          seen(data)->workspace = workspace;
          ext_workspace_handle_v1_add_listener(workspace, &kWorkspace, data);
        },
    .done = [](void *data,
               ext_workspace_manager_v1 *) { ++seen(data)->managerDone; },
    .finished = [](void *, ext_workspace_manager_v1 *) {},
};

sockaddr_un abstractAddress(socklen_t &size) {
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  const std::string name = "kwx-sandbox-" + std::to_string(getpid());
  std::memcpy(address.sun_path + 1, name.data(), name.size());
  size =
      static_cast<socklen_t>(offsetof(sockaddr_un, sun_path) + 1 + name.size());
  return address;
}

} // namespace

int main() {
  auto loop = EventLoop::create();
  auto display = Display::create(*loop);
  auto compositor = Compositor::create(*display, {DRM_FORMAT_ARGB8888});
  auto seat = Seat::create(*display, "seat0");
  auto shapes = CursorShapeManager::create(*display);
  auto toplevels = ForeignToplevels::create(*display);
  auto workspaces = WorkspaceManager::create(*display);
  auto security = SecurityContextManager::create(*display);
  OutputInfo info;
  info.name = "OUT-1";
  info.mode = {800, 600, 60000, true};
  info.logicalWidth = 800;
  info.logicalHeight = 600;
  auto output = OutputGlobal::create(*display, info);
  KWX_CHECK(compositor && seat && shapes && toplevels && workspaces &&
            security && output);
  seat->setCapabilities(Seat::Pointer);
  const auto socket = display->addSocket();

  std::vector<Surface *> surfaces;
  auto added = compositor->newSurface.connect(
      [&](Surface &s) { surfaces.push_back(&s); });
  CursorShapeManager::Shape shape = 0;
  auto shaped = shapes->requestShape.connect(
      [&](const CursorShapeManager::Request &r) { shape = r.shape; });
  std::vector<WorkspaceManager::Request> requests;
  auto committed = workspaces->committed.connect(
      [&](const std::vector<WorkspaceManager::Request> &r) { requests = r; });
  std::unique_ptr<ForeignToplevel> toplevel;
  std::unique_ptr<WorkspaceGroup> group;
  std::unique_ptr<Workspace> workspace;
  bool maximize = false, close = false;
  Signal<bool>::Connection maximized;
  Signal<>::Connection closed;

  test::Steps steps;
  Seen s;
  std::thread clientThread([&] {
    Client client(socket);
    auto *wlSeat = client.bind<wl_seat>(wl_seat_interface, 9);
    client.bind<wl_output>(wl_output_interface, 4);
    client.keep(wl_compositor_create_surface(client.compositor));
    auto *pointer = client.keep(wl_seat_get_pointer(wlSeat));
    wl_pointer_add_listener(pointer, &kPointer, &s);
    auto *list = client.bind<ext_foreign_toplevel_list_v1>(
        ext_foreign_toplevel_list_v1_interface, 1);
    ext_foreign_toplevel_list_v1_add_listener(list, &kExtList, &s);
    auto *wlr = client.bind<zwlr_foreign_toplevel_manager_v1>(
        zwlr_foreign_toplevel_manager_v1_interface, 3);
    zwlr_foreign_toplevel_manager_v1_add_listener(wlr, &kWlrManager, &s);
    auto *spaces = client.bind<ext_workspace_manager_v1>(
        ext_workspace_manager_v1_interface, 1);
    ext_workspace_manager_v1_add_listener(spaces, &kWorkspaces, &s);
    client.roundtrip();
    steps.reached(1);

    client.roundtrip();
    KWX_CHECK(s.extId == "kwx-1" && s.extTitle == "Files" && s.extDone == 1);
    KWX_CHECK(s.wlrTitle == "Files" && s.activated && s.outputEnters == 1 &&
              s.wlrDone == 1);
    KWX_CHECK(s.group && s.workspace && s.workspaceName == "one" &&
              s.workspaceState == Workspace::Active && s.workspaceEnters == 1);
    KWX_CHECK(s.enterSerial != 0);
    auto *device = client.keep(wp_cursor_shape_manager_v1_get_pointer(
        client.bind<wp_cursor_shape_manager_v1>(
            wp_cursor_shape_manager_v1_interface, 2),
        pointer));
    wp_cursor_shape_device_v1_set_shape(device, s.enterSerial,
                                        WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT);
    zwlr_foreign_toplevel_handle_v1_set_maximized(s.wlr);
    zwlr_foreign_toplevel_handle_v1_close(s.wlr);
    ext_workspace_handle_v1_activate(s.workspace);
    ext_workspace_group_handle_v1_create_workspace(s.group, "two");
    ext_workspace_manager_v1_commit(spaces);
    client.roundtrip();
    steps.reached(2);

    client.roundtrip();
    KWX_CHECK(s.extClosed == 1 && s.wlrClosed == 1 && s.workspaceRemoved == 1);
    ext_foreign_toplevel_handle_v1_destroy(s.ext);
    zwlr_foreign_toplevel_handle_v1_destroy(s.wlr);
    ext_workspace_handle_v1_destroy(s.workspace);
    ext_workspace_group_handle_v1_destroy(s.group);

    // A sandbox's socket: its clients carry its context.
    socklen_t size;
    const sockaddr_un address = abstractAddress(size);
    const int listenFd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    KWX_CHECK(listenFd >= 0 &&
              bind(listenFd, reinterpret_cast<const sockaddr *>(&address),
                   size) == 0 &&
              listen(listenFd, 4) == 0);
    int closeFds[2];
    KWX_CHECK(pipe2(closeFds, O_CLOEXEC) == 0);
    auto *context = client.keep(wp_security_context_manager_v1_create_listener(
        client.bind<wp_security_context_manager_v1>(
            wp_security_context_manager_v1_interface, 1),
        listenFd, closeFds[0]));
    ::close(listenFd);
    ::close(closeFds[0]);
    wp_security_context_v1_set_sandbox_engine(context, "test");
    wp_security_context_v1_set_app_id(context, "org.test.App");
    wp_security_context_v1_commit(context);
    KWX_CHECK(client.roundtrip());
    const int sandboxed = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    KWX_CHECK(connect(sandboxed, reinterpret_cast<const sockaddr *>(&address),
                      size) == 0);
    wl_display *inner = wl_display_connect_to_fd(sandboxed);
    KWX_CHECK(inner);
    wl_registry *registry = wl_display_get_registry(inner);
    wl_display_roundtrip(inner);
    wl_registry_destroy(registry);
    steps.reached(3);

    wl_display_disconnect(inner);
    ::close(closeFds[1]);
    client.roundtrip();
    client.disconnect();
    steps.finished = true;
  });

  steps.serve(*loop, [&](int step) {
    switch (step) {
    case 1:
      toplevel = toplevels->add();
      toplevel->setTitle("Files");
      toplevel->setActivated(true);
      toplevel->outputEnter(*output);
      maximized =
          toplevel->requestMaximize.connect([&](bool on) { maximize = on; });
      closed = toplevel->requestClose.connect([&] { close = true; });
      group = workspaces->addGroup();
      workspace = workspaces->addWorkspace();
      workspace->setName("one");
      workspace->setState(Workspace::Active);
      workspace->setGroup(group.get());
      seat->setPointerFocus(surfaces[0], 1, 1);
      break;
    case 2:
      KWX_CHECK(shape == WP_CURSOR_SHAPE_DEVICE_V1_SHAPE_TEXT &&
                std::strcmp(CursorShapeManager::name(shape), "text") == 0);
      KWX_CHECK(maximize && close);
      KWX_CHECK(requests.size() == 2 &&
                requests[0].kind == WorkspaceManager::Request::Activate &&
                requests[0].workspace == workspace.get() &&
                requests[1].kind == WorkspaceManager::Request::Create &&
                requests[1].group == group.get() && requests[1].name == "two");
      toplevel.reset();
      workspace.reset();
      break;
    case 3: {
      KWX_CHECK(!SecurityContextManager::of(surfaces[0]->client()));
      // The sandboxed client is the display's newest.
      wl_client *newest = nullptr;
      wl_client *c;
      wl_client_for_each(c, wl_display_get_client_list(display->native()))
          newest = c;
      const SecurityContext *context = SecurityContextManager::of(newest);
      KWX_CHECK(context && context->appId == "org.test.App" &&
                context->sandboxEngine == "test" &&
                context->instanceId.empty());
      break;
    }
    }
  });
  clientThread.join();
}
