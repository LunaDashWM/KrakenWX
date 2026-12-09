#pragma once

#include "krakenwx/core/Signal.hpp"
#include "krakenwx/wayland/server/Display.hpp"

#include <wayland-server-core.h>

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace kwx::wayland {

class OutputGlobal;
class WorkspaceManager;
class WorkspaceGroup;
struct WorkspaceProtocol;

// One workspace on ext_workspace_manager_v1. Setters send at once; one
// manager `done` follows a batch of them.
class Workspace {
public:
  enum State : std::uint32_t { Active = 1, Urgent = 2, Hidden = 4 };
  enum Capability : std::uint32_t {
    CanActivate = 1,
    CanDeactivate = 2,
    CanRemove = 4,
    CanAssign = 8,
  };

  ~Workspace();
  Workspace(const Workspace &) = delete;
  Workspace &operator=(const Workspace &) = delete;

  WorkspaceGroup *group() const { return group_; }
  void setName(std::string name);
  void setCoordinates(std::vector<std::uint32_t> coordinates);
  void setState(std::uint32_t state);
  void setCapabilities(std::uint32_t capabilities);
  // nullptr: in no group.
  void setGroup(WorkspaceGroup *group);

private:
  friend WorkspaceManager;
  friend WorkspaceGroup;
  friend WorkspaceProtocol;
  Workspace(WorkspaceManager &manager, std::string id);
  void announce(wl_resource *manager);
  void groupEvent(bool enter);

  WorkspaceManager *manager_;
  std::string id_;
  std::string name_;
  std::vector<std::uint32_t> coordinates_;
  std::uint32_t state_ = 0;
  std::uint32_t capabilities_ = 0;
  WorkspaceGroup *group_ = nullptr;
  wl_list handles_;
};

// Workspaces that share outputs.
class WorkspaceGroup {
public:
  enum Capability : std::uint32_t { CanCreateWorkspace = 1 };

  ~WorkspaceGroup();
  WorkspaceGroup(const WorkspaceGroup &) = delete;
  WorkspaceGroup &operator=(const WorkspaceGroup &) = delete;

  void setCapabilities(std::uint32_t capabilities);
  void outputEnter(OutputGlobal &output);
  void outputLeave(OutputGlobal &output);

private:
  friend WorkspaceManager;
  friend Workspace;
  friend WorkspaceProtocol;
  explicit WorkspaceGroup(WorkspaceManager &manager);
  void announce(wl_resource *manager);
  wl_resource *handleFor(wl_client *client) const;

  WorkspaceManager *manager_;
  std::uint32_t capabilities_ = 0;
  struct OnOutput {
    OutputGlobal *output;
    Signal<wl_resource *>::Connection bound;
    Signal<>::Connection destroying;
  };
  std::vector<std::unique_ptr<OnOutput>> outputs_;
  wl_list handles_;
};

// ext_workspace_manager_v1.
class WorkspaceManager {
public:
  static std::unique_ptr<WorkspaceManager> create(Display &display);
  ~WorkspaceManager();
  WorkspaceManager(const WorkspaceManager &) = delete;
  WorkspaceManager &operator=(const WorkspaceManager &) = delete;

  std::unique_ptr<WorkspaceGroup> addGroup();
  // `id`: stable across sessions, or empty.
  std::unique_ptr<Workspace> addWorkspace(std::string id = {});

  struct Request {
    enum Kind { Activate, Deactivate, Remove, Assign, Create } kind;
    Workspace *workspace = nullptr;
    // Assign's target, Create's group.
    WorkspaceGroup *group = nullptr;
    // Create's workspace name.
    std::string name;
  };
  // A client's requests, in order, at its commit.
  Signal<const std::vector<Request> &> committed;

private:
  friend Workspace;
  friend WorkspaceGroup;
  friend WorkspaceProtocol;
  explicit WorkspaceManager(Display &display) : display_(display) {}
  void scheduleDone();
  void forget(const void *object);

  Display &display_;
  wl_global *global_ = nullptr;
  wl_list resources_;
  std::vector<WorkspaceGroup *> groups_;
  std::vector<Workspace *> workspaces_;
  std::unordered_map<wl_client *, std::vector<Request>> pending_;
  wl_event_source *done_ = nullptr;
};

} // namespace kwx::wayland
