#pragma once

#include "krakenwx/scene/Scene.hpp"

#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>

namespace kwx::scene {

// Paints outputs of a scene with one renderer (render::gles::Renderer or
// render::vulkan::Renderer), keeping each output's layers and linear
// composition buffer between frames.
template <typename Renderer> class Painter {
public:
  explicit Painter(Renderer &renderer) : renderer_(renderer) {}
  Painter(const Painter &) = delete;
  Painter &operator=(const Painter &) = delete;

  // Shown where nothing is (premultiplied sRGB).
  void setBackground(const render::Color &color) { background_ = color; }

  // Paints what `output` needs into `target`, a buffer last painted `age`
  // frames ago (0 for unknown), and starts the next frame's damage. Returns
  // the sync file that signals when the GPU is done, or nullopt when the
  // target cannot be rendered into.
  std::optional<UniqueFd> paint(Output &output, const gfx::BufferLock &target,
                                int age);
  // Draws `node`'s subtree, its own transform left out, scaled to fill `into`
  // (ABGR8888): thumbnails and previews. Waits for the GPU.
  bool capture(const Node &node, gfx::MemoryBuffer &into);

private:
  using Texture =
      std::remove_cvref_t<decltype(*std::declval<Renderer &>().createTexture(
          0, 0, false))>;
  using Pass = decltype(std::declval<Renderer &>().begin(
      std::declval<Texture &>(), Region()));

  struct Layer {
    std::unique_ptr<Texture> texture;
    render::Box box;
    float scale = 1;
    bool linear = false;
    // Layer pixels to repaint.
    Region damage;
    std::uint64_t used = 0;
    Signal<const render::Box &>::Connection damaged;
    Signal<>::Connection gone;
  };
  struct State {
    std::unique_ptr<Texture> linear;
    std::unordered_map<const Tree *, Layer> layers;
    Signal<>::Connection gone;
  };

  State &state(Output &output);
  // Brings the layers among `entries` (and theirs) up to date.
  void prepare(State &state, const std::vector<Entry> &entries, float scale,
               bool linear);
  void prepareLayer(State &state, const Tree &tree, float scale, bool linear);
  // Draws `entries` over `damage`, skipping what opaque entries hide; returns
  // the buffer nodes sampled.
  std::vector<BufferNode *> draw(Pass &pass, State &state,
                                 const std::vector<Entry> &entries,
                                 const Region &damage,
                                 const render::Color &clear, bool linear);
  // Submits the pass and tells the sampled nodes when the GPU is done.
  static UniqueFd submit(Pass &pass, const std::vector<BufferNode *> &sampled);

  Renderer &renderer_;
  std::unordered_map<Output *, State> states_;
  std::uint64_t frame_ = 0;
  render::Color background_{0, 0, 0, 1};
};

} // namespace kwx::scene
