#include "krakenwx/render/gles/Renderer.hpp"
#include "krakenwx/core/Log.hpp"

#include "ShaderSources.hpp"
#include "render/Parameters.hpp"

#include <GLES2/gl2ext.h>
#include <drm_fourcc.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>

namespace kwx::render::gles {

using namespace detail;

namespace {

constexpr GLsizeiptr kUniformRingSize = 256 * 1024;

struct UploadFormat {
  std::uint32_t fourcc;
  GLint internal;
  GLenum format;
  GLenum type;
  bool opaque;
  bool swapRedBlue;
};

constexpr std::array<UploadFormat, 11> kUploadFormats{{
    {DRM_FORMAT_ARGB8888, GL_BGRA_EXT, GL_BGRA_EXT, GL_UNSIGNED_BYTE, false,
     false},
    {DRM_FORMAT_XRGB8888, GL_BGRA_EXT, GL_BGRA_EXT, GL_UNSIGNED_BYTE, true,
     false},
    {DRM_FORMAT_ABGR8888, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, false, false},
    {DRM_FORMAT_XBGR8888, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, true, false},
    {DRM_FORMAT_ABGR2101010, GL_RGB10_A2, GL_RGBA,
     GL_UNSIGNED_INT_2_10_10_10_REV, false, false},
    {DRM_FORMAT_XBGR2101010, GL_RGB10_A2, GL_RGBA,
     GL_UNSIGNED_INT_2_10_10_10_REV, true, false},
    {DRM_FORMAT_ARGB2101010, GL_RGB10_A2, GL_RGBA,
     GL_UNSIGNED_INT_2_10_10_10_REV, false, true},
    {DRM_FORMAT_XRGB2101010, GL_RGB10_A2, GL_RGBA,
     GL_UNSIGNED_INT_2_10_10_10_REV, true, true},
    {DRM_FORMAT_ABGR16161616F, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, false,
     false},
    {DRM_FORMAT_XBGR16161616F, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, true, false},
    {DRM_FORMAT_RGB565, GL_RGB565, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, true,
     false},
}};

const UploadFormat *uploadFormat(std::uint32_t fourcc) {
  for (const auto &format : kUploadFormats)
    if (format.fourcc == fourcc)
      return &format;
  return nullptr;
}

GLuint compile(GLenum stage, std::initializer_list<std::string_view> parts) {
  std::string source = "#version 320 es\n";
  for (const auto part : parts)
    source += part;
  const GLuint shader = glCreateShader(stage);
  const char *text = source.c_str();
  glShaderSource(shader, 1, &text, nullptr);
  glCompileShader(shader);
  GLint ok = GL_FALSE;
  glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
  if (!ok) {
    char log[2048];
    glGetShaderInfoLog(shader, sizeof log, nullptr, log);
    logCritical("GLES renderer: shader compilation failed: %s", log);
    glDeleteShader(shader);
    return 0;
  }
  return shader;
}

// Links and deletes `fragment`; `vertex` is kept when `shared`.
GLuint link(GLuint vertex, GLuint fragment, bool shared = false) {
  if (!vertex || !fragment) {
    if (!shared)
      glDeleteShader(vertex);
    glDeleteShader(fragment);
    return 0;
  }
  const GLuint program = glCreateProgram();
  glAttachShader(program, vertex);
  glAttachShader(program, fragment);
  glLinkProgram(program);
  glDetachShader(program, vertex);
  if (!shared)
    glDeleteShader(vertex);
  glDeleteShader(fragment);
  GLint ok = GL_FALSE;
  glGetProgramiv(program, GL_LINK_STATUS, &ok);
  if (!ok) {
    char log[2048];
    glGetProgramInfoLog(program, sizeof log, nullptr, log);
    logCritical("GLES renderer: program link failed: %s", log);
    glDeleteProgram(program);
    return 0;
  }
  return program;
}

} // namespace

Texture::~Texture() {
  Egl::Current current(*renderer_.egl_);
  if (framebuffer_)
    glDeleteFramebuffers(1, &framebuffer_);
  glDeleteTextures(1, &id_);
  renderer_.egl_->destroyImage(image_);
}

std::unique_ptr<Renderer> Renderer::create(gfx::Device &device) {
  auto egl = Egl::create(device);
  if (!egl)
    return nullptr;
  std::unique_ptr<Renderer> renderer(new Renderer(std::move(egl)));
  if (!renderer->initialize())
    return nullptr;
  return renderer;
}

bool Renderer::initialize() {
  Egl::Current current(*egl_);
  using namespace shaders;
  quadVertex_ =
      compile(GL_VERTEX_SHADER, {Prelude_glsl, QuadParams_glsl, Quad_vert});
  if (!quadVertex_)
    return false;
  texture2d_.id =
      link(quadVertex_,
           compile(GL_FRAGMENT_SHADER, {Prelude_glsl, QuadParams_glsl,
                                        Coverage_glsl, Texture_frag}),
           true);
  textureExternal_.id = link(
      quadVertex_,
      compile(GL_FRAGMENT_SHADER,
              {"#extension GL_OES_EGL_image_external_essl3 : require\n"
               "#define EXTERNAL\n",
               Prelude_glsl, QuadParams_glsl, Coverage_glsl, Texture_frag}),
      true);
  rect_.id = link(quadVertex_,
                  compile(GL_FRAGMENT_SHADER, {Prelude_glsl, QuadParams_glsl,
                                               Coverage_glsl, Rect_frag}),
                  true);
  encode_.id = link(compile(GL_VERTEX_SHADER, {Prelude_glsl, Fullscreen_vert}),
                    compile(GL_FRAGMENT_SHADER, {Prelude_glsl, Encode_frag}));
  if (!texture2d_.id || !textureExternal_.id || !rect_.id || !encode_.id)
    return false;

  glGenVertexArrays(1, &vertexArray_);
  glGenBuffers(1, &uniformRing_);
  glBindBuffer(GL_UNIFORM_BUFFER, uniformRing_);
  glBufferData(GL_UNIFORM_BUFFER, kUniformRingSize, nullptr, GL_STREAM_DRAW);
  glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &uniformAlignment_);
  blank_ = createTexture(1, 1, false);
  return blank_ != nullptr;
}

std::unique_ptr<Effect> Renderer::createEffect(std::string_view source) {
  Egl::Current current(*egl_);
  using namespace shaders;
  const GLuint program =
      link(quadVertex_,
           compile(GL_FRAGMENT_SHADER, {Prelude_glsl, Coverage_glsl,
                                        Effect_glsl, source, EffectMain_glsl}),
           true);
  if (!program)
    return nullptr;
  return std::unique_ptr<Effect>(new Effect(*this, program));
}

Effect::~Effect() {
  Egl::Current current(*renderer_.egl_);
  glDeleteProgram(program_);
}

Renderer::~Renderer() {
  Egl::Current current(*egl_);
  imported_.clear();
  for (auto &[buffer, target] : renderBuffers_) {
    glDeleteFramebuffers(1, &target.framebuffer);
    glDeleteRenderbuffers(1, &target.renderbuffer);
    egl_->destroyImage(target.image);
  }
  renderBuffers_.clear();
  glDeleteProgram(texture2d_.id);
  glDeleteProgram(textureExternal_.id);
  glDeleteProgram(rect_.id);
  glDeleteProgram(encode_.id);
  glDeleteShader(quadVertex_);
  blank_.reset();
  glDeleteVertexArrays(1, &vertexArray_);
  glDeleteBuffers(1, &uniformRing_);
}

std::shared_ptr<Texture>
Renderer::texture(const std::shared_ptr<gfx::Buffer> &buffer) {
  if (const auto found = imported_.find(buffer.get()); found != imported_.end())
    return found->second.texture;
  Egl::Current current(*egl_);
  std::shared_ptr<Texture> texture;
  if (const auto *dmabuf = buffer->dmabuf()) {
    EGLImageKHR image = egl_->createImage(*dmabuf);
    if (image == EGL_NO_IMAGE_KHR)
      return nullptr;
    const auto *info = gfx::formatInfo(dmabuf->format);
    texture.reset(new Texture(*this, buffer->width(), buffer->height(),
                              info && info->alpha));
    texture->image_ = image;
    texture->target_ = egl_->externalOnly(dmabuf->format, dmabuf->modifier)
                           ? GL_TEXTURE_EXTERNAL_OES
                           : GL_TEXTURE_2D;
    glGenTextures(1, &texture->id_);
    glBindTexture(texture->target_, texture->id_);
    egl_->imageTargetTexture(texture->target_, image);
  } else if (const auto pixels = buffer->beginAccess()) {
    const auto *format = uploadFormat(pixels->format);
    const auto *info = gfx::formatInfo(pixels->format);
    if (!format || !info) {
      buffer->endAccess();
      return nullptr;
    }
    texture.reset(
        new Texture(*this, buffer->width(), buffer->height(), !format->opaque));
    glGenTextures(1, &texture->id_);
    glBindTexture(GL_TEXTURE_2D, texture->id_);
    if (format->opaque)
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ONE);
    if (format->swapRedBlue) {
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
    }
    glPixelStorei(GL_UNPACK_ROW_LENGTH, pixels->stride / info->bytesPerPixel);
    glTexImage2D(GL_TEXTURE_2D, 0, format->internal, buffer->width(),
                 buffer->height(), 0, format->format, format->type,
                 pixels->data);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    buffer->endAccess();
  } else {
    return nullptr;
  }
  glTexParameteri(texture->target_, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(texture->target_, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  auto &entry = imported_[buffer.get()];
  entry.texture = texture;
  entry.destroyed = buffer->destroying.connect(
      [this, key = buffer.get()] { imported_.erase(key); });
  return texture;
}

bool Renderer::upload(Texture &texture, gfx::Buffer &buffer,
                      const Region &damage) {
  const auto pixels = buffer.beginAccess();
  if (!pixels)
    return false;
  const auto *format = uploadFormat(pixels->format);
  const auto *info = gfx::formatInfo(pixels->format);
  if (!format || !info || texture.target_ != GL_TEXTURE_2D) {
    buffer.endAccess();
    return false;
  }
  Egl::Current current(*egl_);
  glBindTexture(GL_TEXTURE_2D, texture.id_);
  glPixelStorei(GL_UNPACK_ROW_LENGTH, pixels->stride / info->bytesPerPixel);
  Region clipped = damage;
  clipped.intersect(Rect(0, 0, buffer.width(), buffer.height()));
  for (const auto &box : clipped.boxes()) {
    glPixelStorei(GL_UNPACK_SKIP_PIXELS, box.x1);
    glPixelStorei(GL_UNPACK_SKIP_ROWS, box.y1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, box.x1, box.y1, box.x2 - box.x1,
                    box.y2 - box.y1, format->format, format->type,
                    pixels->data);
  }
  glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
  glPixelStorei(GL_UNPACK_SKIP_PIXELS, 0);
  glPixelStorei(GL_UNPACK_SKIP_ROWS, 0);
  buffer.endAccess();
  return true;
}

std::unique_ptr<Texture> Renderer::createTexture(int width, int height,
                                                 bool highPrecision) {
  if (width <= 0 || height <= 0)
    return nullptr;
  Egl::Current current(*egl_);
  std::unique_ptr<Texture> texture(new Texture(*this, width, height, true));
  glGenTextures(1, &texture->id_);
  glBindTexture(GL_TEXTURE_2D, texture->id_);
  glTexStorage2D(GL_TEXTURE_2D, 1, highPrecision ? GL_RGBA16F : GL_RGBA8, width,
                 height);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
  glGenFramebuffers(1, &texture->framebuffer_);
  glBindFramebuffer(GL_FRAMEBUFFER, texture->framebuffer_);
  glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D,
                         texture->id_, 0);
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
    return nullptr;
  return texture;
}

GLuint Renderer::framebufferFor(gfx::Buffer &buffer) {
  if (const auto found = renderBuffers_.find(&buffer);
      found != renderBuffers_.end())
    return found->second.framebuffer;
  const auto *dmabuf = buffer.dmabuf();
  if (!dmabuf)
    return 0;
  RenderBuffer target;
  target.image = egl_->createImage(*dmabuf);
  if (target.image == EGL_NO_IMAGE_KHR)
    return 0;
  glGenRenderbuffers(1, &target.renderbuffer);
  glBindRenderbuffer(GL_RENDERBUFFER, target.renderbuffer);
  egl_->imageTargetRenderbuffer(target.image);
  glGenFramebuffers(1, &target.framebuffer);
  glBindFramebuffer(GL_FRAMEBUFFER, target.framebuffer);
  glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                            GL_RENDERBUFFER, target.renderbuffer);
  if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
    glDeleteFramebuffers(1, &target.framebuffer);
    glDeleteRenderbuffers(1, &target.renderbuffer);
    egl_->destroyImage(target.image);
    return 0;
  }
  target.destroyed = buffer.destroying.connect([this, key = &buffer] {
    const auto found = renderBuffers_.find(key);
    Egl::Current current(*egl_);
    glDeleteFramebuffers(1, &found->second.framebuffer);
    glDeleteRenderbuffers(1, &found->second.renderbuffer);
    egl_->destroyImage(found->second.image);
    renderBuffers_.erase(found);
  });
  const GLuint framebuffer = target.framebuffer;
  renderBuffers_.emplace(&buffer, std::move(target));
  return framebuffer;
}

void Renderer::bindParameters(const void *data, GLsizeiptr size) {
  GLintptr offset = (uniformOffset_ + uniformAlignment_ - 1) /
                    uniformAlignment_ * uniformAlignment_;
  glBindBuffer(GL_UNIFORM_BUFFER, uniformRing_);
  if (offset + size > kUniformRingSize) {
    glBufferData(GL_UNIFORM_BUFFER, kUniformRingSize, nullptr, GL_STREAM_DRAW);
    offset = 0;
  }
  void *mapped =
      glMapBufferRange(GL_UNIFORM_BUFFER, offset, size,
                       GL_MAP_WRITE_BIT | GL_MAP_INVALIDATE_RANGE_BIT |
                           GL_MAP_UNSYNCHRONIZED_BIT);
  std::memcpy(mapped, data, static_cast<std::size_t>(size));
  glUnmapBuffer(GL_UNIFORM_BUFFER);
  glBindBufferRange(GL_UNIFORM_BUFFER, 0, uniformRing_, offset, size);
  uniformOffset_ = offset + size;
}

Pass Renderer::begin(const gfx::BufferLock &target, const Region &damage) {
  egl_->makeCurrent();
  const GLuint framebuffer = target ? framebufferFor(*target.get()) : 0;
  if (!framebuffer)
    return Pass(*this, 0, 0, 0, damage);
  return Pass(*this, framebuffer, target->width(), target->height(), damage);
}

Pass Renderer::begin(Texture &target, const Region &damage) {
  egl_->makeCurrent();
  return Pass(*this, target.framebuffer_, target.width_, target.height_,
              damage);
}

Pass::Pass(Renderer &renderer, GLuint framebuffer, int width, int height,
           const Region &damage)
    : renderer_(&renderer), framebuffer_(framebuffer), width_(width),
      height_(height), projection_(Mat3::projection(width, height)) {
  if (!framebuffer_)
    return;
  Region clipped = damage;
  clipped.intersect(Rect(0, 0, width, height));
  for (const auto &box : clipped.boxes())
    damage_.emplace_back(box.x1, box.y1, box.x2 - box.x1, box.y2 - box.y1);
  glBindFramebuffer(GL_FRAMEBUFFER, framebuffer_);
  glViewport(0, 0, width, height);
  glEnable(GL_SCISSOR_TEST);
  glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
  glBindVertexArray(renderer.vertexArray_);
}

void Pass::forEachDamage(const Mat3 &transform, auto &&draw) {
  const Rect bounds =
      clip_ ? quadBounds(transform).intersected(*clip_) : quadBounds(transform);
  for (const auto &rect : damage_) {
    const Rect visible = rect.intersected(bounds);
    if (visible.isEmpty())
      continue;
    glScissor(visible.x(), visible.y(), visible.width(), visible.height());
    draw();
  }
}

void Pass::waitFor(UniqueFd syncFile) {
  renderer_->egl_->waitFence(std::move(syncFile));
}

void Pass::clear(const Color &color) {
  glClearColor(color.r, color.g, color.b, color.a);
  for (const auto &rect : damage_) {
    glScissor(rect.x(), rect.y(), rect.width(), rect.height());
    glClear(GL_COLOR_BUFFER_BIT);
  }
}

void Pass::bind(GLenum unit, Texture &texture, Filter filter) {
  glActiveTexture(unit);
  glBindTexture(texture.target_, texture.id_);
  if (!texture.filterSet_ || texture.filter_ != filter) {
    const GLint mode = filter == Filter::Linear ? GL_LINEAR : GL_NEAREST;
    glTexParameteri(texture.target_, GL_TEXTURE_MIN_FILTER, mode);
    glTexParameteri(texture.target_, GL_TEXTURE_MAG_FILTER, mode);
    texture.filter_ = filter;
    texture.filterSet_ = true;
  }
}

void Pass::drawEffect(Effect &effect, Texture *image, Texture *image1,
                      const EffectDraw &draw) {
  Texture &first = image ? *image : *renderer_->blank_;
  const EffectParams params =
      effectParams(projection_, draw, first.width_, first.height_);
  glUseProgram(effect.program_);
  bind(GL_TEXTURE1, image1 ? *image1 : *renderer_->blank_, Filter::Linear);
  bind(GL_TEXTURE0, first, draw.filter);
  renderer_->bindParameters(&params, sizeof params);
  if (draw.blend)
    glEnable(GL_BLEND);
  else
    glDisable(GL_BLEND);
  forEachDamage(draw.quad.transform,
                [] { glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); });
}

void Pass::drawTexture(Texture &texture, const TextureDraw &draw) {
  const QuadParams params =
      textureParams(projection_, draw, texture.width_, texture.height_);
  auto &program = texture.target_ == GL_TEXTURE_EXTERNAL_OES
                      ? renderer_->textureExternal_
                      : renderer_->texture2d_;
  glUseProgram(program.id);
  bind(GL_TEXTURE0, texture, draw.filter);
  renderer_->bindParameters(&params, sizeof params);
  if (texture.alpha_ || draw.opacity < 1 || rounded(draw.quad.radii))
    glEnable(GL_BLEND);
  else
    glDisable(GL_BLEND);
  forEachDamage(draw.quad.transform,
                [] { glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); });
}

void Pass::drawRect(const RectDraw &draw) {
  const QuadParams params = rectParams(projection_, draw);
  glUseProgram(renderer_->rect_.id);
  renderer_->bindParameters(&params, sizeof params);
  if (draw.color.a < 1 || rounded(draw.quad.radii))
    glEnable(GL_BLEND);
  else
    glDisable(GL_BLEND);
  forEachDamage(draw.quad.transform,
                [] { glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); });
}

void Pass::encode(Texture &linear, const Encoding &encoding) {
  const EncodeParams params = encodeParams(encoding);
  glUseProgram(renderer_->encode_.id);
  bind(GL_TEXTURE0, linear, Filter::Nearest);
  renderer_->bindParameters(&params, sizeof params);
  glDisable(GL_BLEND);
  forEachDamage(
      Mat3::scale(static_cast<float>(width_), static_cast<float>(height_)),
      [] { glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); });
}

bool Pass::read(const Rect &rect, gfx::MemoryBuffer &into) {
  if (rect.isEmpty() || rect.width() > into.width() ||
      rect.height() > into.height() ||
      !Rect(0, 0, width_, height_).contains(rect))
    return false;
  const auto pixels = into.beginAccess();
  if (!pixels || pixels->format != DRM_FORMAT_ABGR8888)
    return false;
  glPixelStorei(GL_PACK_ROW_LENGTH, into.stride() / 4);
  glReadPixels(rect.x(), rect.y(), rect.width(), rect.height(), GL_RGBA,
               GL_UNSIGNED_BYTE, into.data());
  glPixelStorei(GL_PACK_ROW_LENGTH, 0);
  return glGetError() == GL_NO_ERROR;
}

UniqueFd Pass::submit() {
  if (!framebuffer_)
    return {};
  framebuffer_ = 0;
  return renderer_->egl_->createFence();
}

} // namespace kwx::render::gles
