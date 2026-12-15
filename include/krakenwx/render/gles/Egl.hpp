#pragma once

#include "krakenwx/core/UniqueFd.hpp"
#include "krakenwx/gfx/Buffer.hpp"
#include "krakenwx/gfx/Device.hpp"
#include "krakenwx/gfx/Format.hpp"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>

#include <memory>
#include <vector>

namespace kwx::render::gles {

// The EGL display and OpenGL ES context of one DRM device: platform
// selection, dmabuf formats and images, fences, context state and GPU reset
// detection. It takes the newest OpenGL ES it gets, from 3.2 down to 2.0
// (KRAKENWX_GLES_VERSION, e.g. "3.0", caps it), and reports what that
// context can do; the renderer adapts to it.
class Egl {
public:
  // What the context offers beyond OpenGL ES 2.0.
  struct Capabilities {
    // OpenGL ES version times ten: 20, 30, 31 or 32.
    int version = 32;
    // FP16 render targets, for linear composition (else 8 bits).
    bool halfFloatTarget = false;
    // Sync files out of and into the GPU (else glFinish and CPU waits).
    bool nativeFences = false;
    // Sampling GL_TEXTURE_EXTERNAL_OES images from this version's GLSL.
    bool externalImages = false;
    // fwidth() in GLSL ES 1.00 (antialiased corners).
    bool derivatives = false;
    // highp floats in fragment shaders (always from OpenGL ES 3.0).
    bool fragmentHighp = true;
    // GL_UNPACK_ROW_LENGTH and friends, GL_PACK_ROW_LENGTH.
    bool unpackRowLength = false;
    bool packRowLength = false;
  };

  static std::unique_ptr<Egl> create(gfx::Device &device);
  ~Egl();
  Egl(const Egl &) = delete;
  Egl &operator=(const Egl &) = delete;

  EGLDisplay display() const { return display_; }
  EGLContext context() const { return context_; }
  void makeCurrent() const;

  // Makes the context current and restores whatever EGL state was current
  // before, so callers using their own contexts are left undisturbed.
  class Current {
  public:
    explicit Current(const Egl &egl);
    ~Current();
    Current(const Current &) = delete;
    Current &operator=(const Current &) = delete;

  private:
    EGLDisplay display_;
    EGLContext context_;
    EGLSurface draw_;
    EGLSurface read_;
  };

  // Dmabufs the context can sample, and those it can render into.
  const gfx::FormatSet &textureFormats() const { return textureFormats_; }
  const gfx::FormatSet &renderFormats() const { return renderFormats_; }
  // Formats that can only be sampled as GL_TEXTURE_EXTERNAL_OES.
  bool externalOnly(std::uint32_t format, std::uint64_t modifier) const;

  EGLImageKHR createImage(const gfx::Dmabuf &dmabuf) const;
  void destroyImage(EGLImageKHR image) const;
  void imageTargetTexture(GLenum target, EGLImageKHR image) const;
  void imageTargetRenderbuffer(EGLImageKHR image) const;

  // A sync file signalling when the commands issued so far complete.
  UniqueFd createFence() const;
  // Makes the GPU wait for `syncFile` before later commands.
  bool waitFence(UniqueFd syncFile) const;

  // True once the context was lost to a GPU reset; it must be recreated.
  bool lost() const;

  const Capabilities &capabilities() const { return capabilities_; }

private:
  struct Procs;
  Egl();
  bool initialize(gfx::Device &device);
  bool chooseDisplay(gfx::Device &device, const char *clientExtensions);
  // Mesa's software device (llvmpipe).
  bool chooseSoftware(const std::vector<EGLint> &attributes);
  bool createContext(const char *displayExtensions);
  void queryCapabilities(const char *displayExtensions);
  void queryFormats();

  std::unique_ptr<Procs> procs_;
  EGLDisplay display_ = EGL_NO_DISPLAY;
  EGLContext context_ = EGL_NO_CONTEXT;
  EGLDeviceEXT device_ = EGL_NO_DEVICE_EXT;
  bool trackedReferences_ = false;
  bool resetNotification_ = false;
  bool importModifiers_ = false;
  Capabilities capabilities_;
  gfx::FormatSet textureFormats_;
  gfx::FormatSet renderFormats_;
  gfx::FormatSet externalOnly_;
};

} // namespace kwx::render::gles
