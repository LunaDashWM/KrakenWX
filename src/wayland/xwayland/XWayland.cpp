#include "krakenwx/wayland/xwayland/XWayland.hpp"

#include "krakenwx/core/Log.hpp"
#include "krakenwx/wayland/server/Display.hpp"
#include "krakenwx/wayland/server/Surface.hpp"
#include "wayland/xwayland/Xwm.hpp"

#include "xwayland-shell-v1-protocol.h"

#include <fcntl.h>
#include <signal.h>
#include <sys/pidfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wayland-server-core.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

extern char **environ;

namespace kwx::wayland {

namespace {

UniqueFd listenOn(const std::string &name, bool abstract) {
  sockaddr_un address{};
  address.sun_family = AF_UNIX;
  if (name.size() + 1 >= sizeof address.sun_path)
    return {};
  std::memcpy(address.sun_path + abstract, name.data(), name.size());
  const auto length = static_cast<socklen_t>(
      offsetof(sockaddr_un, sun_path) + abstract + name.size() + !abstract);
  UniqueFd fd(::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0));
  if (!fd ||
      ::bind(fd.get(), reinterpret_cast<sockaddr *>(&address), length) != 0 ||
      ::listen(fd.get(), 16) != 0)
    return {};
  return fd;
}

// Takes /tmp/.XN-lock, writing our pid; a lock left by a dead process is
// taken over.
UniqueFd lockDisplay(const std::string &path) {
  for (int attempt = 0; attempt < 2; ++attempt) {
    UniqueFd fd(
        open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0444));
    if (fd) {
      char pid[16];
      const int n = std::snprintf(pid, sizeof pid, "%10d\n", getpid());
      if (write(fd.get(), pid, static_cast<std::size_t>(n)) != n) {
        unlink(path.c_str());
        return {};
      }
      return fd;
    }
    if (errno != EEXIST)
      return {};
    UniqueFd existing(open(path.c_str(), O_RDONLY | O_CLOEXEC));
    char text[16] = {};
    if (!existing || read(existing.get(), text, 11) != 11)
      return {};
    const long owner = std::strtol(text, nullptr, 10);
    if (owner <= 0 || kill(static_cast<pid_t>(owner), 0) == 0 || errno != ESRCH)
      return {};
    unlink(path.c_str());
  }
  return {};
}

} // namespace

// Xwayland's process, its sockets and the shell only it sees.
struct XWaylandServer {
  explicit XWaylandServer(XWayland &owner) : owner(owner) {}
  ~XWaylandServer() {
    stop();
    for (const std::string &path : {socketPath, lockPath})
      if (!path.empty())
        unlink(path.c_str());
  }

  bool openDisplay();
  void armLazy();
  bool start();
  void stop();
  void started();
  void exited();
  void surfaceSerial(Surface &surface, std::uint64_t serial) {
    if (owner.xwm_)
      owner.xwm_->surfaceSerial(surface, serial);
  }

  XWayland &owner;
  int number = -1;
  std::string socketPath;
  std::string lockPath;
  UniqueFd unixSocket;
  UniqueFd abstractSocket;
  std::vector<std::unique_ptr<EventLoop::Source>> lazyWatches;
  pid_t pid = 0;
  UniqueFd pidfd;
  std::unique_ptr<EventLoop::Source> exitWatch;
  UniqueFd displayFd;
  std::unique_ptr<EventLoop::Source> readyWatch;
  UniqueFd wmFd;
  wl_client *client = nullptr;
  wl_listener clientDestroyed{};
  wl_global *shell = nullptr;
};

// xwayland_surface_v1: the serial naming an X window, applied on commit.
struct XWaylandSurfaceRole final : SurfaceRole {
  XWaylandSurfaceRole(XWaylandServer &server, Surface &surface,
                      wl_resource *resource)
      : server(server), surface(surface), resource(resource) {}
  ~XWaylandSurfaceRole() override {
    if (resource)
      wl_resource_set_user_data(resource, nullptr);
  }
  const char *name() const override { return "xwayland_surface_v1"; }
  void applied() override {
    if (!pending)
      return;
    server.surfaceSerial(surface, std::exchange(pending, 0));
  }

  XWaylandServer &server;
  Surface &surface;
  wl_resource *resource;
  std::uint64_t pending = 0;
  bool serialSet = false;
};

struct XWaylandShellProtocol {
  static void destroy(wl_client *, wl_resource *resource) {
    wl_resource_destroy(resource);
  }

  static void setSerial(wl_client *, wl_resource *resource, std::uint32_t lo,
                        std::uint32_t hi) {
    auto *role =
        static_cast<XWaylandSurfaceRole *>(wl_resource_get_user_data(resource));
    if (!role)
      return;
    if (role->serialSet) {
      wl_resource_post_error(resource,
                             XWAYLAND_SURFACE_V1_ERROR_ALREADY_ASSOCIATED,
                             "the serial was already set");
      return;
    }
    role->serialSet = true;
    role->pending = lo | std::uint64_t(hi) << 32;
  }

  static constexpr struct xwayland_surface_v1_interface kSurface = {
      .set_serial = setSerial,
      .destroy = destroy,
  };

  static void surfaceGone(wl_resource *resource) {
    auto *role =
        static_cast<XWaylandSurfaceRole *>(wl_resource_get_user_data(resource));
    if (!role)
      return;
    role->resource = nullptr;
    role->surface.resetRole();
  }

  static void getSurface(wl_client *client, wl_resource *shell,
                         std::uint32_t id, wl_resource *surfaceResource) {
    auto &server =
        *static_cast<XWaylandServer *>(wl_resource_get_user_data(shell));
    Surface &surface = *Surface::from(surfaceResource);
    wl_resource *resource =
        wl_resource_create(client, &xwayland_surface_v1_interface,
                           wl_resource_get_version(shell), id);
    if (!resource) {
      wl_client_post_no_memory(client);
      return;
    }
    auto role =
        std::make_unique<XWaylandSurfaceRole>(server, surface, resource);
    XWaylandSurfaceRole *raw = role.get();
    if (!surface.setRole(std::move(role), shell,
                         XWAYLAND_SHELL_V1_ERROR_ROLE)) {
      wl_resource_set_implementation(resource, &kSurface, nullptr, nullptr);
      return;
    }
    wl_resource_set_implementation(resource, &kSurface, raw, surfaceGone);
  }

  static constexpr struct xwayland_shell_v1_interface kShell = {
      .destroy = destroy,
      .get_xwayland_surface = getSurface,
  };

  static void bind(wl_client *client, void *data, std::uint32_t version,
                   std::uint32_t id) {
    wl_resource *resource = wl_resource_create(
        client, &xwayland_shell_v1_interface, static_cast<int>(version), id);
    if (!resource) {
      wl_client_post_no_memory(client);
      return;
    }
    wl_resource_set_implementation(resource, &kShell, data, nullptr);
  }
};

bool XWaylandServer::openDisplay() {
  const XWaylandOptions &o = owner.options_;
  mkdir(o.socketDirectory.c_str(), 0700);
  for (int n = 0; n <= 32; ++n) {
    std::string lock = o.lockDirectory + "/.X" + std::to_string(n) + "-lock";
    if (!lockDisplay(lock))
      continue;
    std::string path = o.socketDirectory + "/X" + std::to_string(n);
    UniqueFd abstract;
    if (o.abstractSocket) {
      abstract = listenOn(path, true);
      if (!abstract) {
        unlink(lock.c_str());
        continue;
      }
    }
    unlink(path.c_str());
    UniqueFd socket = listenOn(path, false);
    if (!socket) {
      unlink(lock.c_str());
      continue;
    }
    number = n;
    socketPath = std::move(path);
    lockPath = std::move(lock);
    unixSocket = std::move(socket);
    abstractSocket = std::move(abstract);
    return true;
  }
  logWarning("no free X display for XWayland");
  return false;
}

void XWaylandServer::armLazy() {
  EventLoop &loop = owner.display_.loop();
  for (const UniqueFd *fd : {&unixSocket, &abstractSocket})
    if (*fd)
      lazyWatches.push_back(
          loop.watch(fd->get(), EventLoop::Readable, [this](std::uint32_t) {
            // Copied first: clearing the watches destroys this handler.
            XWaylandServer *self = this;
            self->lazyWatches.clear();
            self->start();
          }));
}

bool XWaylandServer::start() {
  if (pid)
    return true;
  int wayland[2], wm[2], ready[2];
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, wayland) != 0)
    return false;
  UniqueFd waylandOurs(wayland[0]), waylandTheirs(wayland[1]);
  if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, wm) != 0)
    return false;
  UniqueFd wmOurs(wm[0]), wmTheirs(wm[1]);
  if (pipe2(ready, O_CLOEXEC) != 0)
    return false;
  UniqueFd readyOurs(ready[0]), readyTheirs(ready[1]);

  // Everything the child needs is made before fork: it only clears
  // close-on-exec and execs.
  const std::string display = ":" + std::to_string(number);
  const std::string unixFd = std::to_string(unixSocket.get());
  const std::string abstractFd = std::to_string(abstractSocket.get());
  const std::string wmArg = std::to_string(wmTheirs.get());
  const std::string readyArg = std::to_string(readyTheirs.get());
  std::vector<const char *> argv = {owner.options_.program.c_str(),
                                    display.c_str(),
                                    "-rootless",
                                    "-core",
                                    "-nolock",
                                    "-nolisten",
                                    "tcp",
                                    "-nolisten",
                                    "unix",
                                    "-nolisten",
                                    "local",
                                    "-listenfd",
                                    unixFd.c_str()};
  if (abstractSocket) {
    argv.push_back("-listenfd");
    argv.push_back(abstractFd.c_str());
  }
  for (const char *arg : {"-wm", wmArg.c_str(), "-displayfd", readyArg.c_str()})
    argv.push_back(arg);
  argv.push_back(nullptr);
  std::vector<std::string> env;
  for (char **e = environ; *e; ++e)
    if (std::strncmp(*e, "WAYLAND_DISPLAY=", 16) &&
        std::strncmp(*e, "WAYLAND_SOCKET=", 15) &&
        std::strncmp(*e, "DISPLAY=", 8))
      env.emplace_back(*e);
  env.push_back("WAYLAND_SOCKET=" + std::to_string(waylandTheirs.get()));
  std::vector<char *> envp;
  for (std::string &e : env)
    envp.push_back(e.data());
  envp.push_back(nullptr);
  const int inherited[] = {waylandTheirs.get(), wmTheirs.get(),
                           readyTheirs.get(), unixSocket.get(),
                           abstractSocket.get()};

  const pid_t child = fork();
  if (child < 0)
    return false;
  if (child == 0) {
    for (const int fd : inherited)
      if (fd >= 0)
        fcntl(fd, F_SETFD, 0);
    execvpe(argv[0], const_cast<char **>(argv.data()), envp.data());
    _exit(127);
  }
  pid = child;
  pidfd = UniqueFd(pidfd_open(child, 0));
  client = owner.display_.addClient(std::move(waylandOurs));
  if (client) {
    clientDestroyed.notify = [](wl_listener *listener, void *) {
      XWaylandServer *self = wl_container_of(listener, self, clientDestroyed);
      wl_list_remove(&self->clientDestroyed.link);
      self->client = nullptr;
    };
    wl_client_add_destroy_listener(client, &clientDestroyed);
    shell =
        wl_global_create(owner.display_.native(), &xwayland_shell_v1_interface,
                         1, this, XWaylandShellProtocol::bind);
    owner.display_.setGlobalOwner(shell, client);
  }
  wmFd = std::move(wmOurs);
  displayFd = std::move(readyOurs);
  EventLoop &loop = owner.display_.loop();
  readyWatch =
      loop.watch(displayFd.get(), EventLoop::Readable, [this](std::uint32_t) {
        XWaylandServer *self = this;
        self->readyWatch.reset();
        self->started();
      });
  if (pidfd)
    exitWatch =
        loop.watch(pidfd.get(), EventLoop::Readable, [this](std::uint32_t) {
          XWaylandServer *self = this;
          self->exitWatch.reset();
          self->exited();
        });
  return true;
}

void XWaylandServer::started() {
  char text[16] = {};
  if (read(displayFd.get(), text, sizeof text - 1) <= 0)
    return;
  displayFd.reset();
  owner.xwm_ = Xwm::create(owner, std::move(wmFd));
  if (!owner.xwm_) {
    logWarning("XWayland's window manager could not start");
    return;
  }
  owner.xwm_->setSeat(owner.seat_);
  if (owner.cursor_)
    owner.xwm_->setCursor(owner.cursor_->pixels.data(), owner.cursor_->width,
                          owner.cursor_->height, owner.cursor_->hotspotX,
                          owner.cursor_->hotspotY);
  owner.ready.emit();
}

void XWaylandServer::exited() {
  waitpid(pid, nullptr, WNOHANG);
  pid = 0;
  stop();
  if (owner.options_.lazy)
    armLazy();
}

void XWaylandServer::stop() {
  readyWatch.reset();
  exitWatch.reset();
  owner.xwm_.reset();
  if (shell) {
    owner.display_.setGlobalOwner(shell, nullptr);
    wl_global_destroy(std::exchange(shell, nullptr));
  }
  if (client) {
    wl_list_remove(&clientDestroyed.link);
    wl_client_destroy(std::exchange(client, nullptr));
  }
  if (pid) {
    kill(pid, SIGTERM);
    waitpid(std::exchange(pid, 0), nullptr, 0);
  }
  pidfd.reset();
  displayFd.reset();
  wmFd.reset();
}

XWayland::XWayland(Display &display, Compositor &compositor,
                   XWaylandOptions options)
    : display_(display), compositor_(compositor), options_(std::move(options)) {
}

XWayland::~XWayland() { server_.reset(); }

std::unique_ptr<XWayland> XWayland::create(Display &display,
                                           Compositor &compositor,
                                           XWaylandOptions options) {
  std::unique_ptr<XWayland> self(
      new XWayland(display, compositor, std::move(options)));
  self->server_ = std::make_unique<XWaylandServer>(*self);
  XWaylandServer &server = *self->server_;
  if (!server.openDisplay())
    return nullptr;
  self->displayName_ = ":" + std::to_string(server.number);
  if (self->options_.lazy)
    server.armLazy();
  else if (!server.start())
    return nullptr;
  return self;
}

wl_client *XWayland::client() const { return server_->client; }

void XWayland::setSeat(Seat *seat) {
  seat_ = seat;
  if (xwm_)
    xwm_->setSeat(seat);
}

void XWayland::setCursor(const std::uint32_t *pixels, int width, int height,
                         int hotspotX, int hotspotY) {
  cursor_ = Cursor{
      {pixels, pixels + width * height}, width, height, hotspotX, hotspotY};
  if (xwm_)
    xwm_->setCursor(pixels, width, height, hotspotX, hotspotY);
}

} // namespace kwx::wayland
