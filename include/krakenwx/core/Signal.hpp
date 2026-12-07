#pragma once

#include <functional>
#include <utility>

namespace kwx {

// A typed signal. Handlers may disconnect themselves or others, or destroy the
// signal, while it is being emitted.
template <typename... Args> class Signal {
  struct Node {
    Node *prev = nullptr;
    Node *next = nullptr;
    Signal *signal = nullptr;
    std::function<void(Args...)> handler;
    bool running = false;
    bool orphaned = false;
  };

  struct Emission {
    Node *next;
    Emission *outer;
    bool destroyed = false;
  };

public:
  class Connection {
  public:
    Connection() = default;
    Connection(Connection &&other) noexcept
        : node_(std::exchange(other.node_, nullptr)) {}
    Connection &operator=(Connection &&other) noexcept {
      if (this != &other) {
        disconnect();
        node_ = std::exchange(other.node_, nullptr);
      }
      return *this;
    }
    Connection(const Connection &) = delete;
    Connection &operator=(const Connection &) = delete;
    ~Connection() { disconnect(); }

    bool connected() const { return node_ && node_->signal; }

    void disconnect() {
      if (!node_)
        return;
      if (node_->signal)
        node_->signal->unlink(node_);
      if (node_->running)
        node_->orphaned = true;
      else
        delete node_;
      node_ = nullptr;
    }

  private:
    friend Signal;
    explicit Connection(Node *node) : node_(node) {}
    Node *node_ = nullptr;
  };

  Signal() = default;
  Signal(const Signal &) = delete;
  Signal &operator=(const Signal &) = delete;

  ~Signal() {
    for (Node *node = head_; node; node = node->next)
      node->signal = nullptr;
    for (Emission *emission = emitting_; emission; emission = emission->outer)
      emission->destroyed = true;
  }

  [[nodiscard]] Connection connect(std::function<void(Args...)> handler) {
    auto *node = new Node{nullptr, nullptr, this, std::move(handler)};
    if (tail_) {
      tail_->next = node;
      node->prev = tail_;
    } else {
      head_ = node;
    }
    tail_ = node;
    return Connection(node);
  }

  bool empty() const { return !head_; }

  void emit(Args... args) {
    Emission emission{head_, emitting_};
    emitting_ = &emission;
    while (emission.next) {
      Node *node = emission.next;
      emission.next = node->next;
      const bool outerRun = node->running;
      node->running = true;
      node->handler(args...);
      node->running = outerRun;
      if (node->orphaned && !outerRun)
        delete node;
      if (emission.destroyed)
        return;
    }
    emitting_ = emission.outer;
  }

private:
  void unlink(Node *node) {
    for (Emission *emission = emitting_; emission; emission = emission->outer)
      if (emission->next == node)
        emission->next = node->next;
    (node->prev ? node->prev->next : head_) = node->next;
    (node->next ? node->next->prev : tail_) = node->prev;
    node->prev = node->next = nullptr;
    node->signal = nullptr;
  }

  Node *head_ = nullptr;
  Node *tail_ = nullptr;
  Emission *emitting_ = nullptr;
};

} // namespace kwx
