#include "krakenwx/wayland/server/protocols/Workspace.hpp"

#include "krakenwx/wayland/server/OutputGlobal.hpp"

#include "wayland/Resources.hpp"

#include "ext-workspace-v1-protocol.h"

#include <algorithm>

namespace kwx::wayland {

namespace {

template <typename T> T *data(wl_resource *resource) {
  return static_cast<T *>(wl_resource_get_user_data(resource));
}

void sendArray(wl_resource *handle, const std::vector<std::uint32_t> &values) {
  wl_array array;
  wl_array_init(&array);
  for (const std::uint32_t v : values)
    *static_cast<std::uint32_t *>(wl_array_add(&array, sizeof v)) = v;
  ext_workspace_handle_v1_send_coordinates(handle, &array);
  wl_array_release(&array);
}

} // namespace

struct WorkspaceProtocol {
  using Kind = WorkspaceManager::Request::Kind;
  static void queue(wl_resource *handle, Kind kind, Workspace *workspace,
                    WorkspaceGroup *group, std::string name) {
    WorkspaceManager *manager =
        workspace ? workspace->manager_ : group->manager_;
    if (manager)
      manager->pending_[wl_resource_get_client(handle)].push_back(
          {kind, workspace, group, std::move(name)});
  }

  static constexpr struct ext_workspace_handle_v1_interface kWorkspace = {
      .destroy = destroyResource,
      .activate =
          [](wl_client *, wl_resource *r) {
            if (auto *w = data<Workspace>(r))
              queue(r, Kind::Activate, w, nullptr, {});
          },
      .deactivate =
          [](wl_client *, wl_resource *r) {
            if (auto *w = data<Workspace>(r))
              queue(r, Kind::Deactivate, w, nullptr, {});
          },
      .assign =
          [](wl_client *, wl_resource *r, wl_resource *group) {
            auto *w = data<Workspace>(r);
            auto *g = data<WorkspaceGroup>(group);
            if (w && g)
              queue(r, Kind::Assign, w, g, {});
          },
      .remove =
          [](wl_client *, wl_resource *r) {
            if (auto *w = data<Workspace>(r))
              queue(r, Kind::Remove, w, nullptr, {});
          },
  };

  static constexpr struct ext_workspace_group_handle_v1_interface kGroup = {
      .create_workspace =
          [](wl_client *, wl_resource *r, const char *name) {
            if (auto *g = data<WorkspaceGroup>(r))
              queue(r, Kind::Create, nullptr, g, name);
          },
      .destroy = destroyResource,
  };

  static constexpr struct ext_workspace_manager_v1_interface kManager = {
      .commit =
          [](wl_client *client, wl_resource *r) {
            auto *m = data<WorkspaceManager>(r);
            if (!m)
              return;
            const auto it = m->pending_.find(client);
            if (it == m->pending_.end())
              return;
            const std::vector<WorkspaceManager::Request> requests =
                std::move(it->second);
            m->pending_.erase(it);
            m->committed.emit(requests);
          },
      .stop =
          [](wl_client *, wl_resource *r) {
            if (!data<WorkspaceManager>(r))
              return;
            wl_resource_set_user_data(r, nullptr);
            unlink(r);
            wl_list_init(wl_resource_get_link(r));
            ext_workspace_manager_v1_send_finished(r);
          },
  };

  static wl_resource *handle(wl_resource *manager, const wl_interface *iface,
                             const void *impl, void *object, wl_list *list) {
    wl_client *client = wl_resource_get_client(manager);
    wl_resource *h =
        wl_resource_create(client, iface, wl_resource_get_version(manager), 0);
    if (!h) {
      wl_client_post_no_memory(client);
      return nullptr;
    }
    wl_resource_set_implementation(h, impl, object, unlink);
    wl_list_insert(list, wl_resource_get_link(h));
    return h;
  }

  static void bind(wl_client *client, void *d, std::uint32_t version,
                   std::uint32_t id) {
    auto *m = static_cast<WorkspaceManager *>(d);
    wl_resource *r =
        wl_resource_create(client, &ext_workspace_manager_v1_interface,
                           static_cast<int>(version), id);
    if (!r) {
      wl_client_post_no_memory(client);
      return;
    }
    wl_resource_set_implementation(r, &kManager, m, [](wl_resource *res) {
      unlink(res);
      if (auto *manager = data<WorkspaceManager>(res))
        manager->pending_.erase(wl_resource_get_client(res));
    });
    wl_list_insert(&m->resources_, wl_resource_get_link(r));
    for (WorkspaceGroup *g : m->groups_)
      g->announce(r);
    for (Workspace *w : m->workspaces_)
      w->announce(r);
    ext_workspace_manager_v1_send_done(r);
  }
};

Workspace::Workspace(WorkspaceManager &manager, std::string id)
    : manager_(&manager), id_(std::move(id)) {
  wl_list_init(&handles_);
  manager.workspaces_.push_back(this);
  wl_resource *r;
  wl_resource_for_each(r, &manager.resources_) { announce(r); }
  manager.scheduleDone();
}

Workspace::~Workspace() {
  setGroup(nullptr);
  wl_resource *h;
  wl_resource_for_each(h, &handles_) {
    ext_workspace_handle_v1_send_removed(h);
  }
  detach(&handles_);
  if (manager_) {
    std::erase(manager_->workspaces_, this);
    manager_->forget(this);
    manager_->scheduleDone();
  }
}

void Workspace::announce(wl_resource *manager) {
  wl_resource *h = WorkspaceProtocol::handle(
      manager, &ext_workspace_handle_v1_interface,
      &WorkspaceProtocol::kWorkspace, this, &handles_);
  if (!h)
    return;
  ext_workspace_manager_v1_send_workspace(manager, h);
  if (!id_.empty())
    ext_workspace_handle_v1_send_id(h, id_.c_str());
  ext_workspace_handle_v1_send_name(h, name_.c_str());
  if (!coordinates_.empty())
    sendArray(h, coordinates_);
  ext_workspace_handle_v1_send_state(h, state_);
  ext_workspace_handle_v1_send_capabilities(h, capabilities_);
  if (group_)
    if (wl_resource *g = group_->handleFor(wl_resource_get_client(h)))
      ext_workspace_group_handle_v1_send_workspace_enter(g, h);
}

void Workspace::setName(std::string name) {
  if (name == name_)
    return;
  name_ = std::move(name);
  wl_resource *h;
  wl_resource_for_each(h, &handles_) {
    ext_workspace_handle_v1_send_name(h, name_.c_str());
  }
  if (manager_)
    manager_->scheduleDone();
}

void Workspace::setCoordinates(std::vector<std::uint32_t> coordinates) {
  if (coordinates == coordinates_)
    return;
  coordinates_ = std::move(coordinates);
  wl_resource *h;
  wl_resource_for_each(h, &handles_) { sendArray(h, coordinates_); }
  if (manager_)
    manager_->scheduleDone();
}

void Workspace::setState(std::uint32_t state) {
  if (state == state_)
    return;
  state_ = state;
  wl_resource *h;
  wl_resource_for_each(h, &handles_) {
    ext_workspace_handle_v1_send_state(h, state_);
  }
  if (manager_)
    manager_->scheduleDone();
}

void Workspace::setCapabilities(std::uint32_t capabilities) {
  if (capabilities == capabilities_)
    return;
  capabilities_ = capabilities;
  wl_resource *h;
  wl_resource_for_each(h, &handles_) {
    ext_workspace_handle_v1_send_capabilities(h, capabilities_);
  }
  if (manager_)
    manager_->scheduleDone();
}

void Workspace::groupEvent(bool enter) {
  wl_resource *h;
  wl_resource_for_each(h, &handles_) {
    wl_resource *g = group_->handleFor(wl_resource_get_client(h));
    if (!g)
      continue;
    if (enter)
      ext_workspace_group_handle_v1_send_workspace_enter(g, h);
    else
      ext_workspace_group_handle_v1_send_workspace_leave(g, h);
  }
}

void Workspace::setGroup(WorkspaceGroup *group) {
  if (group == group_)
    return;
  if (group_)
    groupEvent(false);
  group_ = group;
  if (group_)
    groupEvent(true);
  if (manager_)
    manager_->scheduleDone();
}

WorkspaceGroup::WorkspaceGroup(WorkspaceManager &manager) : manager_(&manager) {
  wl_list_init(&handles_);
  manager.groups_.push_back(this);
  wl_resource *r;
  wl_resource_for_each(r, &manager.resources_) { announce(r); }
  manager.scheduleDone();
}

WorkspaceGroup::~WorkspaceGroup() {
  if (manager_)
    for (Workspace *w : std::vector(manager_->workspaces_))
      if (w->group_ == this)
        w->setGroup(nullptr);
  wl_resource *h;
  wl_resource_for_each(h, &handles_) {
    ext_workspace_group_handle_v1_send_removed(h);
  }
  detach(&handles_);
  if (manager_) {
    std::erase(manager_->groups_, this);
    manager_->forget(this);
    manager_->scheduleDone();
  }
}

wl_resource *WorkspaceGroup::handleFor(wl_client *client) const {
  wl_resource *h;
  wl_resource_for_each(h, const_cast<wl_list *>(&handles_)) {
    if (wl_resource_get_client(h) == client)
      return h;
  }
  return nullptr;
}

void WorkspaceGroup::announce(wl_resource *manager) {
  wl_resource *h = WorkspaceProtocol::handle(
      manager, &ext_workspace_group_handle_v1_interface,
      &WorkspaceProtocol::kGroup, this, &handles_);
  if (!h)
    return;
  ext_workspace_manager_v1_send_workspace_group(manager, h);
  ext_workspace_group_handle_v1_send_capabilities(h, capabilities_);
  for (const auto &on : outputs_)
    for (wl_resource *o : on->output->resources(wl_resource_get_client(h)))
      ext_workspace_group_handle_v1_send_output_enter(h, o);
}

void WorkspaceGroup::setCapabilities(std::uint32_t capabilities) {
  if (capabilities == capabilities_)
    return;
  capabilities_ = capabilities;
  wl_resource *h;
  wl_resource_for_each(h, &handles_) {
    ext_workspace_group_handle_v1_send_capabilities(h, capabilities_);
  }
  if (manager_)
    manager_->scheduleDone();
}

void WorkspaceGroup::outputEnter(OutputGlobal &output) {
  if (std::ranges::any_of(
          outputs_, [&](const auto &on) { return on->output == &output; }))
    return;
  auto on = std::make_unique<OnOutput>();
  on->output = &output;
  on->bound = output.bound.connect([this](wl_resource *resource) {
    forClient(&handles_, wl_resource_get_client(resource), [&](wl_resource *h) {
      ext_workspace_group_handle_v1_send_output_enter(h, resource);
    });
    if (manager_)
      manager_->scheduleDone();
  });
  on->destroying =
      output.destroying.connect([this, &output] { outputLeave(output); });
  outputs_.push_back(std::move(on));
  wl_resource *h;
  wl_resource_for_each(h, &handles_) {
    for (wl_resource *o : output.resources(wl_resource_get_client(h)))
      ext_workspace_group_handle_v1_send_output_enter(h, o);
  }
  if (manager_)
    manager_->scheduleDone();
}

void WorkspaceGroup::outputLeave(OutputGlobal &output) {
  const auto it = std::ranges::find_if(
      outputs_, [&](const auto &on) { return on->output == &output; });
  if (it == outputs_.end())
    return;
  wl_resource *h;
  wl_resource_for_each(h, &handles_) {
    for (wl_resource *o : output.resources(wl_resource_get_client(h)))
      ext_workspace_group_handle_v1_send_output_leave(h, o);
  }
  outputs_.erase(it);
  if (manager_)
    manager_->scheduleDone();
}

std::unique_ptr<WorkspaceManager> WorkspaceManager::create(Display &display) {
  std::unique_ptr<WorkspaceManager> self(new WorkspaceManager(display));
  wl_list_init(&self->resources_);
  self->global_ =
      wl_global_create(display.native(), &ext_workspace_manager_v1_interface, 1,
                       self.get(), WorkspaceProtocol::bind);
  return self->global_ ? std::move(self) : nullptr;
}

WorkspaceManager::~WorkspaceManager() {
  if (done_)
    wl_event_source_remove(done_);
  for (WorkspaceGroup *g : groups_)
    g->manager_ = nullptr;
  for (Workspace *w : workspaces_)
    w->manager_ = nullptr;
  detach(&resources_);
  wl_global_destroy(global_);
}

std::unique_ptr<WorkspaceGroup> WorkspaceManager::addGroup() {
  return std::unique_ptr<WorkspaceGroup>(new WorkspaceGroup(*this));
}

std::unique_ptr<Workspace> WorkspaceManager::addWorkspace(std::string id) {
  return std::unique_ptr<Workspace>(new Workspace(*this, std::move(id)));
}

void WorkspaceManager::scheduleDone() {
  if (done_)
    return;
  done_ = wl_event_loop_add_idle(
      wl_display_get_event_loop(display_.native()),
      [](void *d) {
        auto *self = static_cast<WorkspaceManager *>(d);
        self->done_ = nullptr;
        wl_resource *r;
        wl_resource_for_each(r, &self->resources_) {
          ext_workspace_manager_v1_send_done(r);
        }
      },
      this);
}

void WorkspaceManager::forget(const void *object) {
  for (auto &[client, requests] : pending_)
    std::erase_if(requests, [object](const Request &r) {
      return r.workspace == object || r.group == object;
    });
}

} // namespace kwx::wayland
