#pragma once

#include "krakenwx/core/Region.hpp"
#include "krakenwx/render/Types.hpp"
#include "krakenwx/render/gles/Egl.hpp"

#include <memory>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace kwx::render::gles {

class Renderer;

// Something to sample: an imported buffer, uploaded pixels, or an offscreen
// layer the renderer draws into.
class Texture {
public:
  ~Texture();
  Texture(const Texture &) = delete;
  Texture &operator=(const Texture &) = delete;

  int width() const { return width_; }
  int height() const { return height_; }
  bool alpha() const { return alpha_; }
  GLuint id() const { return id_; }
  GLenum target() const { return target_; }
  // External-only images cannot feed effects.
  bool external() const { return target_ != GL_TEXTURE_2D; }

private:
  friend Renderer;
  friend class Pass;
  Texture(Renderer &renderer, int width, int height, bool alpha)
      : renderer_(renderer), width_(width), height_(height), alpha_(alpha) {}

  Renderer &renderer_;
  int width_;
  int height_;
  bool alpha_;
  GLuint id_ = 0;
  GLenum target_ = GL_TEXTURE_2D;
  EGLImageKHR image_ = EGL_NO_IMAGE_KHR;
  GLuint framebuffer_ = 0;
  Filter filter_ = Filter::Linear;
  bool filterSet_ = false;
};

// A compiled effect (see render/shaders/Effect.glsl).
class Effect {
public:
  ~Effect();
  Effect(const Effect &) = delete;
  Effect &operator=(const Effect &) = delete;

private:
  friend Renderer;
  friend class Pass;
  Effect(Renderer &renderer, GLuint program)
      : renderer_(renderer), program_(program) {}

  Renderer &renderer_;
  GLuint program_;
};

// Draws into one target. Every draw is clipped to the damage given at begin().
class Pass {
public:
  Pass(Pass &&other) noexcept
      : renderer_(other.renderer_),
        framebuffer_(std::exchange(other.framebuffer_, 0)),
        width_(other.width_), height_(other.height_),
        damage_(std::move(other.damage_)), clip_(other.clip_),
        projection_(other.projection_) {}
  Pass(const Pass &) = delete;
  Pass &operator=(const Pass &) = delete;
  ~Pass() = default;

  explicit operator bool() const { return framebuffer_ != 0; }
  int width() const { return width_; }
  int height() const { return height_; }

  // Makes the GPU wait for `syncFile` (a client buffer's acquire fence).
  void waitFor(UniqueFd syncFile);
  // Limits the following draws (not clears) to `clip`, in target pixels.
  void setClip(std::optional<Rect> clip) { clip_ = clip; }
  void clear(const Color &color);
  void drawTexture(Texture &texture, const TextureDraw &draw);
  void drawRect(const RectDraw &draw);
  // Draws `effect` over the quad, sampling `image` and `image1` (either may
  // be null).
  void drawEffect(Effect &effect, Texture *image, Texture *image1,
                  const EffectDraw &draw);
  // Draws a linear composition with an output's encoding over the target.
  void encode(Texture &linear, const Encoding &encoding);
  // Copies pixels of the target into `into` (ABGR8888) at its origin.
  bool read(const Rect &rect, gfx::MemoryBuffer &into);
  // Ends the pass. The sync file signals when the GPU is done.
  UniqueFd submit();

private:
  friend Renderer;
  Pass(Renderer &renderer, GLuint framebuffer, int width, int height,
       const Region &damage);
  void forEachDamage(const Mat3 &transform, auto &&draw);
  void bind(GLenum unit, Texture &texture, Filter filter);

  Renderer *renderer_;
  GLuint framebuffer_ = 0;
  int width_ = 0;
  int height_ = 0;
  std::vector<Rect> damage_;
  std::optional<Rect> clip_;
  Mat3 projection_;
};

class Renderer {
public:
  static std::unique_ptr<Renderer> create(gfx::Device &device);
  ~Renderer();
  Renderer(const Renderer &) = delete;
  Renderer &operator=(const Renderer &) = delete;

  // Dmabufs it can sample, and those it can render into.
  const gfx::FormatSet &textureFormats() const {
    return egl_->textureFormats();
  }
  const gfx::FormatSet &renderFormats() const { return egl_->renderFormats(); }

  // The texture of a buffer, kept until the buffer goes. Pixel buffers are
  // uploaded whole the first time; then upload() their damage.
  std::shared_ptr<Texture> texture(const std::shared_ptr<gfx::Buffer> &buffer);
  bool upload(Texture &texture, gfx::Buffer &buffer, const Region &damage);
  // An offscreen layer; `highPrecision` gives FP16 for linear composition.
  std::unique_ptr<Texture> createTexture(int width, int height,
                                         bool highPrecision);
  // Compiles an effect: GLSL defining `vec4 effect()` against the interface
  // in render/shaders/Effect.glsl. Null when it does not compile.
  std::unique_ptr<Effect> createEffect(std::string_view source);

  // A pass over a dmabuf (an output or capture buffer) or an offscreen layer.
  // Falsy when the target cannot be rendered into.
  Pass begin(const gfx::BufferLock &target, const Region &damage);
  Pass begin(Texture &target, const Region &damage);

  // For LunaDash's own GL code, which shares this context.
  const Egl &egl() const { return *egl_; }

private:
  friend Texture;
  friend Effect;
  friend Pass;

  struct Program {
    GLuint id = 0;
  };
  struct RenderBuffer {
    EGLImageKHR image = EGL_NO_IMAGE_KHR;
    GLuint renderbuffer = 0;
    GLuint framebuffer = 0;
    Signal<>::Connection destroyed;
  };
  struct Imported {
    std::shared_ptr<Texture> texture;
    Signal<>::Connection destroyed;
  };

  explicit Renderer(std::unique_ptr<Egl> egl) : egl_(std::move(egl)) {}
  bool initialize();
  GLuint framebufferFor(gfx::Buffer &buffer);
  // Copies parameters into the uniform ring and binds them at binding 0.
  void bindParameters(const void *data, GLsizeiptr size);

  std::unique_ptr<Egl> egl_;
  Program texture2d_;
  Program textureExternal_;
  Program rect_;
  Program encode_;
  GLuint quadVertex_ = 0;
  std::unique_ptr<Texture> blank_;
  GLuint vertexArray_ = 0;
  GLuint uniformRing_ = 0;
  GLintptr uniformOffset_ = 0;
  GLint uniformAlignment_ = 256;
  std::unordered_map<gfx::Buffer *, Imported> imported_;
  std::unordered_map<gfx::Buffer *, RenderBuffer> renderBuffers_;
};

} // namespace kwx::render::gles
