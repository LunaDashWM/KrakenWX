#pragma once

#include "krakenwx/core/UniqueFd.hpp"
#include "krakenwx/gfx/Buffer.hpp"
#include "krakenwx/gfx/Device.hpp"
#include "krakenwx/gfx/Format.hpp"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl32.h>

#include <memory>

namespace kwx::render::gles {

// The EGL display and OpenGL ES 3.2 context of one DRM device: platform
// selection, dmabuf formats and images, native fences, context state and GPU
// reset detection.
class Egl {
public:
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

private:
  struct Procs;
  Egl();
  bool initialize(gfx::Device &device);
  bool chooseDisplay(gfx::Device &device, const char *clientExtensions);
  bool createContext(const char *displayExtensions);
  void queryFormats();

  std::unique_ptr<Procs> procs_;
  EGLDisplay display_ = EGL_NO_DISPLAY;
  EGLContext context_ = EGL_NO_CONTEXT;
  EGLDeviceEXT device_ = EGL_NO_DEVICE_EXT;
  bool trackedReferences_ = false;
  bool resetNotification_ = false;
  bool importModifiers_ = false;
  gfx::FormatSet textureFormats_;
  gfx::FormatSet renderFormats_;
  gfx::FormatSet externalOnly_;
};

} // namespace kwx::render::gles
