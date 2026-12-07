#include "krakenwx/render/gles/Renderer.hpp"
#include "krakenwx/core/Log.hpp"

#include "ShaderSources.hpp"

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

namespace {

constexpr GLsizeiptr kUniformRingSize = 256 * 1024;

struct QuadParams {
  float column0[4], column1[4], column2[4];
  float source[4];
  float shape[4];
  float radii[4];
  float color[4];
};

struct EncodeParams {
  float column0[4], column1[4], column2[4];
  float options[4];
};

template <typename Params> void setColumns(Params &params, const Mat3 &m) {
  float *columns[3] = {params.column0, params.column1, params.column2};
  for (int j = 0; j < 3; ++j) {
    columns[j][0] = m(0, j);
    columns[j][1] = m(1, j);
    columns[j][2] = m(2, j);
    columns[j][3] = 0;
  }
}

struct UploadFormat {
  std::uint32_t fourcc;
  GLint internal;
  GLenum format;
  GLenum type;
  bool opaque;
  bool swapRedBlue;
};

constexpr std::array<UploadFormat, 11> kUploadFormats{{
    {DRM_FORMAT_ARGB8888, GL_BGRA_EXT, GL_BGRA_EXT, GL_UNSIGNED_BYTE, false, false},
    {DRM_FORMAT_XRGB8888, GL_BGRA_EXT, GL_BGRA_EXT, GL_UNSIGNED_BYTE, true, false},
    {DRM_FORMAT_ABGR8888, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, false, false},
    {DRM_FORMAT_XBGR8888, GL_RGBA8, GL_RGBA, GL_UNSIGNED_BYTE, true, false},
    {DRM_FORMAT_ABGR2101010, GL_RGB10_A2, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, false, false},
    {DRM_FORMAT_XBGR2101010, GL_RGB10_A2, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, true, false},
    {DRM_FORMAT_ARGB2101010, GL_RGB10_A2, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, false, true},
    {DRM_FORMAT_XRGB2101010, GL_RGB10_A2, GL_RGBA, GL_UNSIGNED_INT_2_10_10_10_REV, true, true},
    {DRM_FORMAT_ABGR16161616F, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, false, false},
    {DRM_FORMAT_XBGR16161616F, GL_RGBA16F, GL_RGBA, GL_HALF_FLOAT, true, false},
    {DRM_FORMAT_RGB565, GL_RGB565, GL_RGB, GL_UNSIGNED_SHORT_5_6_5, true, false},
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

GLuint link(GLuint vertex, GLuint fragment) {
  if (!vertex || !fragment) {
    glDeleteShader(vertex);
    glDeleteShader(fragment);
    return 0;
  }
  const GLuint program = glCreateProgram();
  glAttachShader(program, vertex);
  glAttachShader(program, fragment);
  glLinkProgram(program);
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

// Target-pixel bounds of the unit square under `transform`.
Rect quadBounds(const Mat3 &transform) {
  float left = INFINITY, top = INFINITY, right = -INFINITY, bottom = -INFINITY;
  for (const auto &[x, y] : {std::array<float, 2>{0, 0}, {1, 0}, {0, 1}, {1, 1}}) {
    const auto point = transform.apply(x, y);
    left = std::min(left, point[0]);
    top = std::min(top, point[1]);
    right = std::max(right, point[0]);
    bottom = std::max(bottom, point[1]);
  }
  if (!std::isfinite(left) || !std::isfinite(top) || !std::isfinite(right) ||
      !std::isfinite(bottom))
    return {};
  const int x = static_cast<int>(std::floor(left));
  const int y = static_cast<int>(std::floor(top));
  return {x, y, static_cast<int>(std::ceil(right)) - x,
          static_cast<int>(std::ceil(bottom)) - y};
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
  const GLuint quadVertex[3] = {
      compile(GL_VERTEX_SHADER, {Prelude_glsl, QuadParams_glsl, Quad_vert}),
      compile(GL_VERTEX_SHADER, {Prelude_glsl, QuadParams_glsl, Quad_vert}),
      compile(GL_VERTEX_SHADER, {Prelude_glsl, QuadParams_glsl, Quad_vert})};
  texture2d_.id = link(quadVertex[0],
                       compile(GL_FRAGMENT_SHADER,
                               {Prelude_glsl, QuadParams_glsl, Texture_frag}));
  textureExternal_.id = link(
      quadVertex[1],
      compile(GL_FRAGMENT_SHADER,
              {"#extension GL_OES_EGL_image_external_essl3 : require\n"
               "#define EXTERNAL\n",
               Prelude_glsl, QuadParams_glsl, Texture_frag}));
  rect_.id = link(quadVertex[2],
                  compile(GL_FRAGMENT_SHADER,
                          {Prelude_glsl, QuadParams_glsl, Rect_frag}));
  encode_.id =
      link(compile(GL_VERTEX_SHADER, {Prelude_glsl, Fullscreen_vert}),
           compile(GL_FRAGMENT_SHADER, {Prelude_glsl, Encode_frag}));
  if (!texture2d_.id || !textureExternal_.id || !rect_.id || !encode_.id)
    return false;

  glGenVertexArrays(1, &vertexArray_);
  glGenBuffers(1, &uniformRing_);
  glBindBuffer(GL_UNIFORM_BUFFER, uniformRing_);
  glBufferData(GL_UNIFORM_BUFFER, kUniformRingSize, nullptr, GL_STREAM_DRAW);
  glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &uniformAlignment_);
  return true;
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
    texture.reset(new Texture(*this, buffer->width(), buffer->height(),
                              !format->opaque));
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
  glTexStorage2D(GL_TEXTURE_2D, 1, highPrecision ? GL_RGBA16F : GL_RGBA8,
                 width, height);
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
  void *mapped = glMapBufferRange(
      GL_UNIFORM_BUFFER, offset, size,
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
  const Rect bounds = quadBounds(transform);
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

void Pass::drawTexture(Texture &texture, const TextureDraw &draw) {
  const float width = static_cast<float>(texture.width_);
  const float height = static_cast<float>(texture.height_);
  const Box source =
      draw.source.empty() ? Box{0, 0, width, height} : draw.source;
  QuadParams params{};
  setColumns(params, projection_ * draw.quad.transform);
  std::copy_n(std::array<float, 4>{source.x / width, source.y / height,
                                   source.width / width,
                                   source.height / height}
                  .data(),
              4, params.source);
  std::copy_n(std::array<float, 4>{draw.quad.width, draw.quad.height,
                                   draw.opacity,
                                   static_cast<float>(draw.decode)}
                  .data(),
              4, params.shape);
  std::copy_n(draw.quad.radii.data(), 4, params.radii);
  const bool rounded = std::ranges::any_of(draw.quad.radii,
                                           [](float r) { return r > 0; });

  auto &program = texture.target_ == GL_TEXTURE_EXTERNAL_OES
                      ? renderer_->textureExternal_
                      : renderer_->texture2d_;
  glUseProgram(program.id);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(texture.target_, texture.id_);
  if (!texture.filterSet_ || texture.filter_ != draw.filter) {
    const GLint filter = draw.filter == Filter::Linear ? GL_LINEAR : GL_NEAREST;
    glTexParameteri(texture.target_, GL_TEXTURE_MIN_FILTER, filter);
    glTexParameteri(texture.target_, GL_TEXTURE_MAG_FILTER, filter);
    texture.filter_ = draw.filter;
    texture.filterSet_ = true;
  }
  renderer_->bindParameters(&params, sizeof params);
  if (texture.alpha_ || draw.opacity < 1 || rounded)
    glEnable(GL_BLEND);
  else
    glDisable(GL_BLEND);
  forEachDamage(draw.quad.transform,
                [] { glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); });
}

void Pass::drawRect(const RectDraw &draw) {
  QuadParams params{};
  setColumns(params, projection_ * draw.quad.transform);
  std::copy_n(std::array<float, 4>{draw.quad.width, draw.quad.height, 1, 0}
                  .data(),
              4, params.shape);
  std::copy_n(draw.quad.radii.data(), 4, params.radii);
  std::copy_n(std::array<float, 4>{draw.color.r, draw.color.g, draw.color.b,
                                   draw.color.a}
                  .data(),
              4, params.color);
  const bool rounded = std::ranges::any_of(draw.quad.radii,
                                           [](float r) { return r > 0; });
  glUseProgram(renderer_->rect_.id);
  renderer_->bindParameters(&params, sizeof params);
  if (draw.color.a < 1 || rounded)
    glEnable(GL_BLEND);
  else
    glDisable(GL_BLEND);
  forEachDamage(draw.quad.transform,
                [] { glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); });
}

void Pass::encode(Texture &linear, const Encoding &encoding) {
  EncodeParams params{};
  setColumns(params, encoding.matrix);
  params.options[0] = static_cast<float>(encoding.transfer);
  params.options[1] = encoding.scale;
  glUseProgram(renderer_->encode_.id);
  glActiveTexture(GL_TEXTURE0);
  glBindTexture(GL_TEXTURE_2D, linear.id_);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
  glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
  linear.filter_ = Filter::Nearest;
  linear.filterSet_ = true;
  renderer_->bindParameters(&params, sizeof params);
  glDisable(GL_BLEND);
  forEachDamage(Mat3::scale(static_cast<float>(width_),
                            static_cast<float>(height_)),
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
