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

// The vec4 members of each parameter block, in order (render/Parameters.hpp);
// `u` is the effect's array of eight.
struct BlockMember {
  const char *name;
  int count;
};
constexpr BlockMember kQuadMembers[] = {{"column0", 1}, {"column1", 1},
                                        {"column2", 1}, {"source", 1},
                                        {"shape", 1},   {"radii", 1},
                                        {"color", 1}};
constexpr BlockMember kEncodeMembers[] = {
    {"column0", 1}, {"column1", 1}, {"column2", 1}, {"options", 1}};
static_assert(sizeof(QuadParams) == sizeof kQuadMembers / sizeof *kQuadMembers * 16);
static_assert(sizeof(EncodeParams) ==
              sizeof kEncodeMembers / sizeof *kEncodeMembers * 16);
static_assert(sizeof(EffectParams) == sizeof(QuadParams) + 8 * 16);

const char *blockName(ParameterBlock block) {
  switch (block) {
  case ParameterBlock::Quad: return "QuadParams";
  case ParameterBlock::Effect: return "EffectParams";
  case ParameterBlock::Encode: return "EncodeParams";
  }
  return "";
}

} // namespace

Texture::~Texture() {
  Egl::Current current(*renderer_.egl_);
  if (framebuffer_)
    glDeleteFramebuffers(1, &framebuffer_);
  glDeleteTextures(1, &id_);
  renderer_.egl_->destroyImage(image_);
}

GLuint Renderer::compile(GLenum stage,
                         std::initializer_list<std::string_view> parts,
                         bool external) const {
  const auto &caps = egl_->capabilities();
  std::string source;
  switch (caps.version) {
  case 32: source = "#version 320 es\n"; break;
  case 31: source = "#version 310 es\n"; break;
  case 30: source = "#version 300 es\n#define GLES3_0\n"; break;
  default: source = "#version 100\n#define GLES2\n"; break;
  }
  if (!caps.fragmentHighp)
    source += "#define MEDIUMP\n";
  // Extensions come before anything but the preprocessor.
  if (caps.version < 30) {
    if (stage == GL_FRAGMENT_SHADER && caps.derivatives)
      source += "#extension GL_OES_standard_derivatives : enable\n";
    if (external)
      source += "#extension GL_OES_EGL_image_external : require\n";
  } else if (external) {
    source += "#extension GL_OES_EGL_image_external_essl3 : require\n";
  }
  if (external)
    source += "#define EXTERNAL\n";
  if (stage == GL_VERTEX_SHADER)
    source += "#define VERTEX_STAGE\n";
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

Program Renderer::link(GLuint vertex, GLuint fragment, ParameterBlock block,
                       bool shared) const {
  const int version = egl_->capabilities().version;
  if (!vertex || !fragment) {
    if (!shared)
      glDeleteShader(vertex);
    glDeleteShader(fragment);
    return {};
  }
  Program program;
  program.id = glCreateProgram();
  glAttachShader(program.id, vertex);
  glAttachShader(program.id, fragment);
  if (version < 30)
    glBindAttribLocation(program.id, 0, "kwxCorner");
  glLinkProgram(program.id);
  glDetachShader(program.id, vertex);
  if (!shared)
    glDeleteShader(vertex);
  glDeleteShader(fragment);
  GLint ok = GL_FALSE;
  glGetProgramiv(program.id, GL_LINK_STATUS, &ok);
  if (!ok) {
    char log[2048];
    glGetProgramInfoLog(program.id, sizeof log, nullptr, log);
    logCritical("GLES renderer: program link failed: %s", log);
    glDeleteProgram(program.id);
    return {};
  }
  if (version >= 31)
    return program;
  // No binding layouts: samplers and the parameter block are bound by name.
  glUseProgram(program.id);
  if (const GLint image = glGetUniformLocation(program.id, "image"); image >= 0)
    glUniform1i(image, 0);
  if (const GLint image1 = glGetUniformLocation(program.id, "image1");
      image1 >= 0)
    glUniform1i(image1, 1);
  if (version >= 30) {
    const GLuint index = glGetUniformBlockIndex(program.id, blockName(block));
    if (index != GL_INVALID_INDEX)
      glUniformBlockBinding(program.id, index, 0);
    return program;
  }
  // GLSL ES 1.00: the block is a uniform struct `p`; find each member.
  const auto add = [&](const BlockMember &member, int slot) {
    const std::string name = std::string("p.") + member.name +
                             (member.count > 1 ? "[0]" : "");
    const GLint location = glGetUniformLocation(program.id, name.c_str());
    if (location >= 0)
      program.uniforms.push_back({location, slot, member.count});
  };
  int slot = 0;
  if (block == ParameterBlock::Encode) {
    for (const auto &member : kEncodeMembers)
      add(member, slot++);
  } else {
    for (const auto &member : kQuadMembers)
      add(member, slot++);
    if (block == ParameterBlock::Effect)
      add({"u", 8}, slot);
  }
  return program;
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
  const auto &caps = egl_->capabilities();
  quadVertex_ =
      compile(GL_VERTEX_SHADER, {Prelude_glsl, QuadParams_glsl, Quad_vert});
  effectVertex_ =
      compile(GL_VERTEX_SHADER, {Prelude_glsl, EffectParams_glsl, Quad_vert});
  if (!quadVertex_ || !effectVertex_)
    return false;
  texture2d_ =
      link(quadVertex_,
           compile(GL_FRAGMENT_SHADER, {Prelude_glsl, QuadParams_glsl,
                                        Coverage_glsl, Texture_frag}),
           ParameterBlock::Quad, true);
  // Without a way to sample external images, those formats are not offered.
  if (caps.externalImages)
    textureExternal_ =
        link(quadVertex_,
             compile(GL_FRAGMENT_SHADER,
                     {Prelude_glsl, QuadParams_glsl, Coverage_glsl, Texture_frag},
                     true),
             ParameterBlock::Quad, true);
  rect_ = link(quadVertex_,
               compile(GL_FRAGMENT_SHADER, {Prelude_glsl, QuadParams_glsl,
                                            Coverage_glsl, Rect_frag}),
               ParameterBlock::Quad, true);
  encode_ = link(compile(GL_VERTEX_SHADER, {Prelude_glsl, Fullscreen_vert}),
                 compile(GL_FRAGMENT_SHADER, {Prelude_glsl, Encode_frag}),
                 ParameterBlock::Encode);
  if (!texture2d_.id || (caps.externalImages && !textureExternal_.id) ||
      !rect_.id || !encode_.id)
    return false;

  if (caps.version >= 30) {
    glGenVertexArrays(1, &vertexArray_);
    glGenBuffers(1, &uniformRing_);
    glBindBuffer(GL_UNIFORM_BUFFER, uniformRing_);
    glBufferData(GL_UNIFORM_BUFFER, kUniformRingSize, nullptr, GL_STREAM_DRAW);
    glGetIntegerv(GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT, &uniformAlignment_);
  } else {
    // The corners in gl_VertexID's order: (0,0), (1,0), (0,1), (1,1).
    static constexpr GLfloat kCorners[] = {0, 0, 1, 0, 0, 1, 1, 1};
    glGenBuffers(1, &cornerBuffer_);
    glBindBuffer(GL_ARRAY_BUFFER, cornerBuffer_);
    glBufferData(GL_ARRAY_BUFFER, sizeof kCorners, kCorners, GL_STATIC_DRAW);
  }
  blank_ = createTexture(1, 1, false);
  return blank_ != nullptr;
}

std::unique_ptr<Effect> Renderer::createEffect(std::string_view source) {
  Egl::Current current(*egl_);
  using namespace shaders;
  Program program =
      link(effectVertex_,
           compile(GL_FRAGMENT_SHADER,
                   {Prelude_glsl, Coverage_glsl, EffectParams_glsl, Effect_glsl,
                    source, EffectMain_glsl}),
           ParameterBlock::Effect, true);
  if (!program.id)
    return nullptr;
  return std::unique_ptr<Effect>(new Effect(*this, std::move(program)));
}

Effect::~Effect() {
  Egl::Current current(*renderer_.egl_);
  glDeleteProgram(program_.id);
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
  glDeleteShader(effectVertex_);
  blank_.reset();
  if (vertexArray_)
    glDeleteVertexArrays(1, &vertexArray_);
  if (uniformRing_)
    glDeleteBuffers(1, &uniformRing_);
  if (cornerBuffer_)
    glDeleteBuffers(1, &cornerBuffer_);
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
    if (texture->target_ == GL_TEXTURE_EXTERNAL_OES && !textureExternal_.id)
      return nullptr;
    glGenTextures(1, &texture->id_);
    glBindTexture(texture->target_, texture->id_);
    egl_->imageTargetTexture(texture->target_, image);
  } else if (const auto pixels = buffer->beginAccess()) {
    const bool es3 = egl_->capabilities().version >= 30;
    const auto *format = uploadFormat(pixels->format);
    const auto *info = gfx::formatInfo(pixels->format);
    // OpenGL ES 2.0 has 8-bit and 565 uploads only, and no swizzles.
    if (!format || !info ||
        (!es3 && (format->swapRedBlue || format->type == GL_HALF_FLOAT ||
                  format->type == GL_UNSIGNED_INT_2_10_10_10_REV))) {
      buffer->endAccess();
      return nullptr;
    }
    texture.reset(
        new Texture(*this, buffer->width(), buffer->height(), !format->opaque));
    glGenTextures(1, &texture->id_);
    glBindTexture(GL_TEXTURE_2D, texture->id_);
    if (es3 && format->opaque)
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_A, GL_ONE);
    if (format->swapRedBlue) {
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_R, GL_BLUE);
      glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_SWIZZLE_B, GL_RED);
    }
    // OpenGL ES 2.0 takes the format as the internal format.
    glTexImage2D(GL_TEXTURE_2D, 0,
                 es3 ? format->internal : static_cast<GLint>(format->format),
                 buffer->width(), buffer->height(), 0, format->format,
                 format->type, nullptr);
    uploadBox(Rect(0, 0, buffer->width(), buffer->height()),
              static_cast<const std::uint8_t *>(pixels->data), pixels->stride,
              info->bytesPerPixel, format->format, format->type);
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
  Region clipped = damage;
  clipped.intersect(Rect(0, 0, buffer.width(), buffer.height()));
  for (const auto &box : clipped.boxes())
    uploadBox(Rect(box.x1, box.y1, box.x2 - box.x1, box.y2 - box.y1),
              static_cast<const std::uint8_t *>(pixels->data), pixels->stride,
              info->bytesPerPixel, format->format, format->type);
  buffer.endAccess();
  return true;
}

void Renderer::uploadBox(const Rect &box, const std::uint8_t *pixels,
                         int stride, int bytesPerPixel, GLenum format,
                         GLenum type) const {
  if (box.isEmpty())
    return;
  const std::uint8_t *first = pixels + static_cast<std::ptrdiff_t>(box.y) * stride +
                              static_cast<std::ptrdiff_t>(box.x) * bytesPerPixel;
  if (egl_->capabilities().unpackRowLength) {
    glPixelStorei(GL_UNPACK_ROW_LENGTH, stride / bytesPerPixel);
    glTexSubImage2D(GL_TEXTURE_2D, 0, box.x, box.y, box.width, box.height,
                    format, type, first);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    return;
  }
  // Rows packed tight upload at once; others one row at a time.
  if (stride == box.width * bytesPerPixel || box.height == 1) {
    glTexSubImage2D(GL_TEXTURE_2D, 0, box.x, box.y, box.width, box.height,
                    format, type, first);
    return;
  }
  for (int row = 0; row < box.height; ++row)
    glTexSubImage2D(GL_TEXTURE_2D, 0, box.x, box.y + row, box.width, 1, format,
                    type, first + static_cast<std::ptrdiff_t>(row) * stride);
}

std::unique_ptr<Texture> Renderer::createTexture(int width, int height,
                                                 bool highPrecision) {
  if (width <= 0 || height <= 0)
    return nullptr;
  Egl::Current current(*egl_);
  const auto &caps = egl_->capabilities();
  if (highPrecision && !caps.halfFloatTarget) {
    // Linear composition at 8 bits: dark gradients band, nothing breaks.
    if (!std::exchange(warnedPrecision_, true))
      logInfo("GLES renderer: no FP16 targets; linear layers use 8 bits.");
    highPrecision = false;
  }
  std::unique_ptr<Texture> texture(new Texture(*this, width, height, true));
  glGenTextures(1, &texture->id_);
  glBindTexture(GL_TEXTURE_2D, texture->id_);
  if (caps.version >= 30)
    glTexStorage2D(GL_TEXTURE_2D, 1, highPrecision ? GL_RGBA16F : GL_RGBA8,
                   width, height);
  else
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA,
                 GL_UNSIGNED_BYTE, nullptr);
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

void Renderer::setParameters(const Program &program, const void *data,
                             GLsizeiptr size) {
  if (egl_->capabilities().version < 30) {
    const auto *slots = static_cast<const GLfloat *>(data);
    for (const auto &uniform : program.uniforms)
      glUniform4fv(uniform.location, uniform.count, slots + 4 * uniform.slot);
    return;
  }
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
  if (renderer.vertexArray_) {
    glBindVertexArray(renderer.vertexArray_);
  } else {
    glBindBuffer(GL_ARRAY_BUFFER, renderer.cornerBuffer_);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
  }
}

void Pass::forEachDamage(const Mat3 &transform, auto &&draw) {
  const Rect bounds =
      clip_ ? quadBounds(transform).intersected(*clip_) : quadBounds(transform);
  for (const auto &rect : damage_) {
    const Rect visible = rect.intersected(bounds);
    if (visible.isEmpty())
      continue;
    glScissor(visible.x, visible.y, visible.width, visible.height);
    draw();
  }
}

void Pass::waitFor(UniqueFd syncFile) {
  renderer_->egl_->waitFence(std::move(syncFile));
}

void Pass::clear(const Color &color) {
  glClearColor(color.r, color.g, color.b, color.a);
  for (const auto &rect : damage_) {
    glScissor(rect.x, rect.y, rect.width, rect.height);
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
  glUseProgram(effect.program_.id);
  bind(GL_TEXTURE1, image1 ? *image1 : *renderer_->blank_, Filter::Linear);
  bind(GL_TEXTURE0, first, draw.filter);
  renderer_->setParameters(effect.program_, &params, sizeof params);
  if (draw.blend)
    glEnable(GL_BLEND);
  else
    glDisable(GL_BLEND);
  forEachDamage(draw.quad.transform,
                [] { glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); });
}

void Pass::drawTexture(Texture &texture, const TextureDraw &draw) {
  QuadParams params =
      textureParams(projection_, draw, texture.width_, texture.height_);
  // Opaque pixels may carry anything in their alpha channel; without
  // swizzles (OpenGL ES 2.0) the shader sets it.
  params.color[3] = texture.alpha_ ? 0.0f : 1.0f;
  auto &program = texture.target_ == GL_TEXTURE_EXTERNAL_OES
                      ? renderer_->textureExternal_
                      : renderer_->texture2d_;
  glUseProgram(program.id);
  bind(GL_TEXTURE0, texture, draw.filter);
  renderer_->setParameters(program, &params, sizeof params);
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
  renderer_->setParameters(renderer_->rect_, &params, sizeof params);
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
  renderer_->setParameters(renderer_->encode_, &params, sizeof params);
  glDisable(GL_BLEND);
  forEachDamage(
      Mat3::scale(static_cast<float>(width_), static_cast<float>(height_)),
      [] { glDrawArrays(GL_TRIANGLE_STRIP, 0, 4); });
}

bool Pass::read(const Rect &rect, gfx::MemoryBuffer &into) {
  if (rect.isEmpty() || rect.width > into.width() ||
      rect.height > into.height() ||
      !Rect(0, 0, width_, height_).contains(rect))
    return false;
  const auto pixels = into.beginAccess();
  if (!pixels || pixels->format != DRM_FORMAT_ABGR8888)
    return false;
  if (renderer_->egl_->capabilities().packRowLength) {
    glPixelStorei(GL_PACK_ROW_LENGTH, into.stride() / 4);
    glReadPixels(rect.x, rect.y, rect.width, rect.height, GL_RGBA,
                 GL_UNSIGNED_BYTE, into.data());
    glPixelStorei(GL_PACK_ROW_LENGTH, 0);
  } else {
    auto *rows = static_cast<std::uint8_t *>(into.data());
    for (int row = 0; row < rect.height; ++row)
      glReadPixels(rect.x, rect.y + row, rect.width, 1, GL_RGBA,
                   GL_UNSIGNED_BYTE,
                   rows + static_cast<std::ptrdiff_t>(row) * into.stride());
  }
  return glGetError() == GL_NO_ERROR;
}

UniqueFd Pass::submit() {
  if (!framebuffer_)
    return {};
  framebuffer_ = 0;
  return renderer_->egl_->createFence();
}

} // namespace kwx::render::gles
