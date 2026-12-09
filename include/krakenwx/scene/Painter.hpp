#pragma once

#include "krakenwx/scene/Scene.hpp"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <unordered_map>
#include <utility>

namespace kwx::scene {

// Paints outputs of a scene with one renderer (render::gles::Renderer or
// render::vulkan::Renderer), keeping each output's layers, effect results
// and linear composition buffer between frames. The renderer must outlive
// it.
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
  // Draws what `output` shows into `into` (ABGR8888, the output's size), in
  // sRGB, leaving its damage alone: screenshots, into memory on GPUs that
  // cannot render into linear buffers. Waits for the GPU.
  bool read(Output &output, gfx::MemoryBuffer &into);

private:
  using Texture =
      std::remove_cvref_t<decltype(*std::declval<Renderer &>().createTexture(
          0, 0, false))>;
  using Effect =
      std::remove_cvref_t<decltype(*std::declval<Renderer &>().createEffect(
          ""))>;
  using Pass = decltype(std::declval<Renderer &>().begin(
      std::declval<Texture &>(), Region()));

  enum Builtin {
    ShadowEffect,
    BorderEffect,
    ColorEffect,
    DissolveEffect,
    KawaseDown,
    KawaseUp,
    BackdropEffect,
    BuiltinCount,
  };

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
  // What was behind `area` (target pixels), blurred.
  struct Backdrop {
    std::vector<std::unique_ptr<Texture>> levels;
    Rect area;
    bool linear = false;
    std::uint64_t used = 0;
    Signal<>::Connection gone;
  };
  // All but the last step of a node's effect chain, applied offscreen.
  struct Stage {
    std::array<std::unique_ptr<Texture>, 2> textures;
    Texture *result = nullptr;
    std::uint64_t used = 0;
    Signal<>::Connection gone;
  };
  struct State {
    std::unique_ptr<Texture> linear;
    std::unordered_map<const Tree *, Layer> layers;
    std::unordered_map<const Node *, Backdrop> backdrops;
    std::unordered_map<const Node *, Stage> stages;
    Signal<>::Connection gone;
  };
  struct Step {
    Effect *effect;
    render::EffectUniforms uniforms;
  };
  // What a content entry samples.
  struct Input {
    Texture *texture = nullptr;
    std::shared_ptr<Texture> hold;
    render::Quad quad;
    render::Box source;
    render::Transfer decode = render::Transfer::Linear;
    render::Filter filter = render::Filter::Linear;
  };
  struct Custom {
    std::weak_ptr<const EffectSource> source;
    std::unique_ptr<Effect> effect;
  };

  State &state(Output &output);
  Effect *builtin(Builtin which);
  Effect *custom(const std::shared_ptr<const EffectSource> &source);
  // The effects that change a node's pixels, in order.
  std::vector<Step> chain(const Node &node, bool linear);
  // The texture of a buffer node, its pending pixels uploaded.
  std::shared_ptr<Texture> texture(BufferNode &node);
  bool input(State &state, const Entry &entry, bool linear, Input &input);
  // Brings what `entries` draw from up to date: layers, effect stages and
  // backdrops. `changed` is what changed on the target since its last frame.
  void prepare(State &state, const std::vector<Entry> &entries, float scale,
               bool linear, const Region &changed, const Rect &bounds);
  void prepareLayer(State &state, const Tree &tree, float scale, bool linear);
  void prepareStage(State &state, const Entry &entry, bool linear);
  void prepareBackdrop(State &state, const std::vector<Entry> &entries,
                       std::size_t index, bool linear, const Region &changed,
                       const Rect &bounds);
  void evict(State &state);
  // Draws `entries` over `damage`, skipping what opaque entries hide; returns
  // the buffer nodes sampled.
  std::vector<BufferNode *> draw(Pass &pass, State &state,
                                 const std::vector<Entry> &entries,
                                 const Region &damage,
                                 const render::Color &clear, bool linear);
  void drawContent(Pass &pass, State &state, const Entry &entry, bool linear,
                   std::vector<BufferNode *> &sampled);
  void drawPart(Pass &pass, State &state, const Entry &entry, bool linear);
  // Submits the pass and tells the sampled nodes when the GPU is done.
  static UniqueFd submit(Pass &pass, const std::vector<BufferNode *> &sampled);

  Renderer &renderer_;
  std::unordered_map<Output *, State> states_;
  std::array<std::unique_ptr<Effect>, BuiltinCount> builtins_;
  std::array<bool, BuiltinCount> failed_{};
  std::unordered_map<const EffectSource *, Custom> customs_;
  std::uint64_t frame_ = 0;
  render::Color background_{0, 0, 0, 1};
};

} // namespace kwx::scene
