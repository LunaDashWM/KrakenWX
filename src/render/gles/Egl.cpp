#include "krakenwx/render/gles/Egl.hpp"
#include "krakenwx/core/Log.hpp"

#include <GLES2/gl2ext.h>
#include <drm_fourcc.h>
#include <poll.h>
#include <sys/stat.h>
#include <xf86drm.h>

#include <cerrno>
#include <cstdlib>
#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace kwx::render::gles {

struct Egl::Procs {
  PFNEGLQUERYDEVICESEXTPROC queryDevices = nullptr;
  PFNEGLQUERYDEVICESTRINGEXTPROC queryDeviceString = nullptr;
  PFNEGLGETPLATFORMDISPLAYEXTPROC getPlatformDisplay = nullptr;
  PFNEGLDEBUGMESSAGECONTROLKHRPROC debugMessageControl = nullptr;
  PFNEGLCREATEIMAGEKHRPROC createImage = nullptr;
  PFNEGLDESTROYIMAGEKHRPROC destroyImage = nullptr;
  PFNEGLQUERYDMABUFFORMATSEXTPROC queryDmabufFormats = nullptr;
  PFNEGLQUERYDMABUFMODIFIERSEXTPROC queryDmabufModifiers = nullptr;
  PFNEGLCREATESYNCKHRPROC createSync = nullptr;
  PFNEGLDESTROYSYNCKHRPROC destroySync = nullptr;
  PFNEGLWAITSYNCKHRPROC waitSync = nullptr;
  PFNEGLDUPNATIVEFENCEFDANDROIDPROC dupNativeFence = nullptr;
  PFNEGLGETDISPLAYDRIVERNAMEPROC driverName = nullptr;
  PFNGLEGLIMAGETARGETTEXTURE2DOESPROC imageTargetTexture = nullptr;
  PFNGLEGLIMAGETARGETRENDERBUFFERSTORAGEOESPROC imageTargetRenderbuffer =
      nullptr;
  PFNGLDEBUGMESSAGECALLBACKKHRPROC debugMessageCallback = nullptr;
  PFNGLDEBUGMESSAGECONTROLKHRPROC glDebugMessageControl = nullptr;
  PFNGLGETGRAPHICSRESETSTATUSEXTPROC resetStatus = nullptr;
};

namespace {

bool hasExtension(const char *list, std::string_view name) {
  if (!list)
    return false;
  std::string_view rest(list);
  while (!rest.empty()) {
    const auto end = rest.find(' ');
    if (rest.substr(0, end) == name)
      return true;
    if (end == std::string_view::npos)
      break;
    rest.remove_prefix(end + 1);
  }
  return false;
}

bool requireAll(const char *list, std::initializer_list<std::string_view> names,
                const char *where) {
  bool complete = true;
  for (const auto name : names)
    if (!hasExtension(list, name)) {
      logCritical("EGL: %s lacks %.*s.", where, static_cast<int>(name.size()),
                  name.data());
      complete = false;
    }
  return complete;
}

// OpenGL ES versions to try, newest first, times ten; KRAKENWX_GLES_VERSION
// ("3.0", "2.0", ...) caps them, for drivers that misreport or for testing.
std::vector<int> contextVersions() {
  std::vector<int> versions{32, 31, 30, 20};
  if (const char *cap = std::getenv("KRAKENWX_GLES_VERSION")) {
    const std::string_view text(cap);
    if (text.size() == 3 && text[1] == '.' && text[0] >= '2' && text[0] <= '3' &&
        text[2] >= '0' && text[2] <= '9') {
      const int limit = (text[0] - '0') * 10 + (text[2] - '0');
      std::erase_if(versions, [&](int version) { return version > limit; });
    }
  }
  return versions;
}

template <typename Proc> bool load(Proc &proc, const char *name) {
  proc = reinterpret_cast<Proc>(eglGetProcAddress(name));
  if (!proc)
    logCritical("EGL: %s is missing.", name);
  return proc != nullptr;
}

const char *eglErrorName(EGLint error) {
  switch (error) {
  case EGL_SUCCESS:
    return "EGL_SUCCESS";
  case EGL_NOT_INITIALIZED:
    return "EGL_NOT_INITIALIZED";
  case EGL_BAD_ACCESS:
    return "EGL_BAD_ACCESS";
  case EGL_BAD_ALLOC:
    return "EGL_BAD_ALLOC";
  case EGL_BAD_ATTRIBUTE:
    return "EGL_BAD_ATTRIBUTE";
  case EGL_BAD_CONTEXT:
    return "EGL_BAD_CONTEXT";
  case EGL_BAD_CONFIG:
    return "EGL_BAD_CONFIG";
  case EGL_BAD_CURRENT_SURFACE:
    return "EGL_BAD_CURRENT_SURFACE";
  case EGL_BAD_DISPLAY:
    return "EGL_BAD_DISPLAY";
  case EGL_BAD_DEVICE_EXT:
    return "EGL_BAD_DEVICE_EXT";
  case EGL_BAD_SURFACE:
    return "EGL_BAD_SURFACE";
  case EGL_BAD_MATCH:
    return "EGL_BAD_MATCH";
  case EGL_BAD_PARAMETER:
    return "EGL_BAD_PARAMETER";
  case EGL_BAD_NATIVE_PIXMAP:
    return "EGL_BAD_NATIVE_PIXMAP";
  case EGL_BAD_NATIVE_WINDOW:
    return "EGL_BAD_NATIVE_WINDOW";
  case EGL_CONTEXT_LOST:
    return "EGL_CONTEXT_LOST";
  default:
    return "unknown EGL error";
  }
}

void EGLAPIENTRY eglDebug(EGLenum error, const char *command, EGLint type,
                          EGLLabelKHR, EGLLabelKHR, const char *message) {
  const char *text = message ? message : "";
  if (type == EGL_DEBUG_MSG_CRITICAL_KHR || type == EGL_DEBUG_MSG_ERROR_KHR)
    logWarning("EGL: %s: %s (%s)", command, text,
               eglErrorName(static_cast<EGLint>(error)));
  else
    logInfo("EGL: %s: %s", command, text);
}

void GL_APIENTRY glDebug(GLenum, GLenum type, GLuint, GLenum severity,
                         GLsizei length, const GLchar *message, const void *) {
  if (severity == GL_DEBUG_SEVERITY_NOTIFICATION_KHR)
    return;
  logWarning("GL: %.*s%s", static_cast<int>(length), message,
             type == GL_DEBUG_TYPE_ERROR_KHR ? " (error)" : "");
}

} // namespace

Egl::Egl() : procs_(std::make_unique<Procs>()) {}

std::unique_ptr<Egl> Egl::create(gfx::Device &device) {
  std::unique_ptr<Egl> egl(new Egl);
  if (!egl->initialize(device))
    return nullptr;
  return egl;
}

bool Egl::initialize(gfx::Device &device) {
  const char *client = eglQueryString(EGL_NO_DISPLAY, EGL_EXTENSIONS);
  if (!requireAll(client, {"EGL_EXT_platform_base"}, "the EGL client") ||
      !load(procs_->getPlatformDisplay, "eglGetPlatformDisplayEXT"))
    return false;

  if (hasExtension(client, "EGL_KHR_debug") &&
      load(procs_->debugMessageControl, "eglDebugMessageControlKHR")) {
    const EGLAttrib levels[] = {EGL_DEBUG_MSG_CRITICAL_KHR,
                                EGL_TRUE,
                                EGL_DEBUG_MSG_ERROR_KHR,
                                EGL_TRUE,
                                EGL_DEBUG_MSG_WARN_KHR,
                                EGL_TRUE,
                                EGL_DEBUG_MSG_INFO_KHR,
                                EGL_FALSE,
                                EGL_NONE};
    procs_->debugMessageControl(eglDebug, levels);
  }

  if (!chooseDisplay(device, client))
    return false;
  EGLint major = 0, minor = 0;
  if (!eglInitialize(display_, &major, &minor)) {
    logCritical("EGL: initialization failed (%s).",
                eglErrorName(eglGetError()));
    return false;
  }
  const char *extensions = eglQueryString(display_, EGL_EXTENSIONS);
  if (!requireAll(extensions,
                  {"EGL_KHR_surfaceless_context", "EGL_KHR_no_config_context",
                   "EGL_KHR_image_base", "EGL_EXT_image_dma_buf_import"},
                  "the EGL display") ||
      !load(procs_->createImage, "eglCreateImageKHR") ||
      !load(procs_->destroyImage, "eglDestroyImageKHR") ||
      !load(procs_->imageTargetTexture, "glEGLImageTargetTexture2DOES") ||
      !load(procs_->imageTargetRenderbuffer,
            "glEGLImageTargetRenderbufferStorageOES"))
    return false;
  importModifiers_ =
      hasExtension(extensions, "EGL_EXT_image_dma_buf_import_modifiers") &&
      load(procs_->queryDmabufFormats, "eglQueryDmaBufFormatsEXT") &&
      load(procs_->queryDmabufModifiers, "eglQueryDmaBufModifiersEXT");

  const char *driver = nullptr;
  if (hasExtension(extensions, "EGL_MESA_query_driver") &&
      load(procs_->driverName, "eglGetDisplayDriverName"))
    driver = procs_->driverName(display_);
  logInfo("EGL %d.%d, %s%s%s", major, minor,
          eglQueryString(display_, EGL_VENDOR), driver ? ", driver " : "",
          driver ? driver : "");

  if (!createContext(extensions))
    return false;
  makeCurrent();
  const char *gl = reinterpret_cast<const char *>(glGetString(GL_EXTENSIONS));
  if (!requireAll(gl, {"GL_OES_EGL_image", "GL_EXT_texture_format_BGRA8888"},
                  "OpenGL ES"))
    return false;
  logInfo("GL renderer: %s, %s",
          reinterpret_cast<const char *>(glGetString(GL_RENDERER)),
          reinterpret_cast<const char *>(glGetString(GL_VERSION)));
  queryCapabilities(extensions);
  if (hasExtension(gl, "GL_KHR_debug") &&
      load(procs_->debugMessageCallback, "glDebugMessageCallbackKHR") &&
      load(procs_->glDebugMessageControl, "glDebugMessageControlKHR")) {
    glEnable(GL_DEBUG_OUTPUT_KHR);
    procs_->debugMessageCallback(glDebug, nullptr);
    procs_->glDebugMessageControl(GL_DONT_CARE, GL_DONT_CARE,
                                  GL_DEBUG_SEVERITY_NOTIFICATION_KHR, 0,
                                  nullptr, GL_FALSE);
  }
  queryFormats();
  if (textureFormats_.empty()) {
    logCritical("EGL: no dmabuf formats.");
    return false;
  }
  return true;
}

bool Egl::chooseDisplay(gfx::Device &device, const char *client) {
  std::vector<EGLAttrib> attributes;
  if (hasExtension(client, "EGL_KHR_display_reference")) {
    attributes = {EGL_TRACK_REFERENCES_KHR, EGL_TRUE};
    trackedReferences_ = true;
  }
  attributes.push_back(EGL_NONE);
  std::vector<EGLint> intAttributes(attributes.begin(), attributes.end());

  // The device platform needs no window system and names the exact GPU.
  const bool devices =
      hasExtension(client, "EGL_EXT_platform_device") &&
      hasExtension(client, "EGL_EXT_device_enumeration") &&
      load(procs_->queryDevices, "eglQueryDevicesEXT") &&
      load(procs_->queryDeviceString, "eglQueryDeviceStringEXT");
  // Mesa's switch to its software rasterizer (llvmpipe): for a GPU whose
  // driver is missing or broken.
  const char *forceSoftware = std::getenv("LIBGL_ALWAYS_SOFTWARE");
  if (devices && forceSoftware && std::string_view(forceSoftware) == "1" &&
      chooseSoftware(intAttributes))
    return true;
  if (devices) {
    drmDevicePtr ours = nullptr;
    if (drmGetDevice2(device.fd(), 0, &ours) == 0) {
      EGLint count = 0;
      procs_->queryDevices(0, nullptr, &count);
      std::vector<EGLDeviceEXT> devices(static_cast<std::size_t>(count));
      procs_->queryDevices(count, devices.data(), &count);
      for (EGLDeviceEXT candidate : devices) {
        if (!hasExtension(procs_->queryDeviceString(candidate, EGL_EXTENSIONS),
                          "EGL_EXT_device_drm"))
          continue;
        const char *path =
            procs_->queryDeviceString(candidate, EGL_DRM_DEVICE_FILE_EXT);
        struct stat info{};
        drmDevicePtr theirs = nullptr;
        if (!path || stat(path, &info) != 0 ||
            drmGetDeviceFromDevId(info.st_rdev, 0, &theirs) != 0)
          continue;
        const bool same = drmDevicesEqual(ours, theirs);
        drmFreeDevice(&theirs);
        if (same) {
          device_ = candidate;
          break;
        }
      }
      drmFreeDevice(&ours);
    }
    if (device_ != EGL_NO_DEVICE_EXT)
      display_ = procs_->getPlatformDisplay(EGL_PLATFORM_DEVICE_EXT, device_,
                                            intAttributes.data());
    if (display_ != EGL_NO_DISPLAY)
      return true;
  }
  // Drivers without an EGL device for this GPU still offer GBM.
  if (hasExtension(client, "EGL_KHR_platform_gbm") ||
      hasExtension(client, "EGL_MESA_platform_gbm"))
    display_ = procs_->getPlatformDisplay(EGL_PLATFORM_GBM_KHR, device.gbm(),
                                          intAttributes.data());
  // Nothing drives this GPU: draw on the CPU rather than not at all.
  if (display_ == EGL_NO_DISPLAY && devices && chooseSoftware(intAttributes))
    return true;
  if (display_ == EGL_NO_DISPLAY)
    logCritical("EGL: no display for this DRM device.");
  return display_ != EGL_NO_DISPLAY;
}

bool Egl::chooseSoftware(const std::vector<EGLint> &attributes) {
  EGLint count = 0;
  procs_->queryDevices(0, nullptr, &count);
  std::vector<EGLDeviceEXT> devices(static_cast<std::size_t>(count));
  procs_->queryDevices(count, devices.data(), &count);
  for (EGLDeviceEXT candidate : devices) {
    if (!hasExtension(procs_->queryDeviceString(candidate, EGL_EXTENSIONS),
                      "EGL_MESA_device_software"))
      continue;
    display_ = procs_->getPlatformDisplay(EGL_PLATFORM_DEVICE_EXT, candidate,
                                          attributes.data());
    if (display_ != EGL_NO_DISPLAY) {
      device_ = candidate;
      logWarning("EGL: rendering in software (llvmpipe); expect it to be slow.");
      return true;
    }
  }
  return false;
}

bool Egl::createContext(const char *extensions) {
  if (!eglBindAPI(EGL_OPENGL_ES_API))
    return false;
  const bool robust =
      hasExtension(extensions, "EGL_EXT_create_context_robustness");
  for (const int version : contextVersions()) {
    std::vector<EGLint> attributes{EGL_CONTEXT_MAJOR_VERSION, version / 10,
                                   EGL_CONTEXT_MINOR_VERSION, version % 10};
    if (hasExtension(extensions, "EGL_IMG_context_priority"))
      attributes.insert(attributes.end(), {EGL_CONTEXT_PRIORITY_LEVEL_IMG,
                                           EGL_CONTEXT_PRIORITY_HIGH_IMG});
    if (robust)
      attributes.insert(attributes.end(),
                        {EGL_CONTEXT_OPENGL_RESET_NOTIFICATION_STRATEGY_EXT,
                         EGL_LOSE_CONTEXT_ON_RESET_EXT});
    attributes.push_back(EGL_NONE);
    context_ = eglCreateContext(display_, EGL_NO_CONFIG_KHR, EGL_NO_CONTEXT,
                                attributes.data());
    if (context_ != EGL_NO_CONTEXT) {
      capabilities_.version = version;
      resetNotification_ = robust;
      break;
    }
  }
  if (context_ == EGL_NO_CONTEXT) {
    logCritical("EGL: no OpenGL ES context, 2.0 or newer (%s).",
                eglErrorName(eglGetError()));
    return false;
  }
  if (hasExtension(extensions, "EGL_IMG_context_priority")) {
    EGLint priority = 0;
    eglQueryContext(display_, context_, EGL_CONTEXT_PRIORITY_LEVEL_IMG,
                    &priority);
    if (priority != EGL_CONTEXT_PRIORITY_HIGH_IMG)
      logInfo("EGL: high context priority was not granted.");
  }
  return true;
}

void Egl::queryCapabilities(const char *extensions) {
  const char *gl = reinterpret_cast<const char *>(glGetString(GL_EXTENSIONS));
  Capabilities &c = capabilities_;
  const bool es3 = c.version >= 30;
  c.halfFloatTarget =
      c.version >= 32 || (es3 && hasExtension(gl, "GL_EXT_color_buffer_half_float"));
  c.nativeFences =
      hasExtension(extensions, "EGL_ANDROID_native_fence_sync") &&
      hasExtension(extensions, "EGL_KHR_wait_sync") &&
      load(procs_->createSync, "eglCreateSyncKHR") &&
      load(procs_->destroySync, "eglDestroySyncKHR") &&
      load(procs_->waitSync, "eglWaitSyncKHR") &&
      load(procs_->dupNativeFence, "eglDupNativeFenceFDANDROID");
  c.externalImages = hasExtension(gl, es3 ? "GL_OES_EGL_image_external_essl3"
                                          : "GL_OES_EGL_image_external");
  c.derivatives = es3 || hasExtension(gl, "GL_OES_standard_derivatives");
  if (!es3) {
    GLint range[2] = {}, precision = 0;
    glGetShaderPrecisionFormat(GL_FRAGMENT_SHADER, GL_HIGH_FLOAT, range,
                               &precision);
    c.fragmentHighp = precision > 0;
  }
  c.unpackRowLength = es3 || hasExtension(gl, "GL_EXT_unpack_subimage");
  c.packRowLength = es3 || hasExtension(gl, "GL_NV_pack_subimage");
  if (resetNotification_ && c.version < 32 &&
      !((hasExtension(gl, "GL_EXT_robustness") &&
         load(procs_->resetStatus, "glGetGraphicsResetStatusEXT")) ||
        (hasExtension(gl, "GL_KHR_robustness") &&
         load(procs_->resetStatus, "glGetGraphicsResetStatusKHR"))))
    resetNotification_ = false;

  std::string missing;
  for (const auto &[has, what] :
       {std::pair{c.halfFloatTarget, "FP16 targets (linear composition at 8 bits)"},
        {c.nativeFences, "native fences (CPU waits)"},
        {c.externalImages, "external images (no YUV buffers)"},
        {c.derivatives, "derivatives (aliased corners)"},
        {c.fragmentHighp, "highp (mediump shading)"}})
    if (!has)
      missing += missing.empty() ? std::string(what) : std::string(", ") + what;
  logInfo("OpenGL ES %d.%d renderer%s%s", c.version / 10, c.version % 10,
          missing.empty() ? "" : "; without ", missing.c_str());
}

void Egl::queryFormats() {
  if (!importModifiers_) {
    // Without modifier queries every renderable format has the implicit one.
    for (const std::uint32_t format :
         {DRM_FORMAT_ARGB8888, DRM_FORMAT_XRGB8888, DRM_FORMAT_ABGR8888,
          DRM_FORMAT_XBGR8888}) {
      textureFormats_.add(format, DRM_FORMAT_MOD_INVALID);
      renderFormats_.add(format, DRM_FORMAT_MOD_INVALID);
    }
    return;
  }
  EGLint count = 0;
  if (!procs_->queryDmabufFormats(display_, 0, nullptr, &count) || count <= 0)
    return;
  std::vector<EGLint> formats(static_cast<std::size_t>(count));
  procs_->queryDmabufFormats(display_, count, formats.data(), &count);
  for (const EGLint signedFormat : formats) {
    const auto format = static_cast<std::uint32_t>(signedFormat);
    const bool renderable = gfx::formatInfo(format) != nullptr;
    EGLint modifierCount = 0;
    procs_->queryDmabufModifiers(display_, signedFormat, 0, nullptr, nullptr,
                                 &modifierCount);
    std::vector<EGLuint64KHR> modifiers(
        static_cast<std::size_t>(std::max(modifierCount, 0)));
    std::vector<EGLBoolean> externalOnly(modifiers.size());
    if (modifierCount > 0)
      procs_->queryDmabufModifiers(display_, signedFormat, modifierCount,
                                   modifiers.data(), externalOnly.data(),
                                   &modifierCount);
    // The implicit modifier works when every modifier of the format works.
    bool allExternal = !modifiers.empty();
    for (std::size_t i = 0; i < modifiers.size(); ++i) {
      // External-only images need a shader that samples them.
      if (!externalOnly[i] || capabilities_.externalImages)
        textureFormats_.add(format, modifiers[i]);
      if (externalOnly[i])
        externalOnly_.add(format, modifiers[i]);
      else {
        allExternal = false;
        if (renderable)
          renderFormats_.add(format, modifiers[i]);
      }
    }
    if (!allExternal || capabilities_.externalImages)
      textureFormats_.add(format, DRM_FORMAT_MOD_INVALID);
    if (allExternal)
      externalOnly_.add(format, DRM_FORMAT_MOD_INVALID);
    else if (renderable)
      renderFormats_.add(format, DRM_FORMAT_MOD_INVALID);
  }
}

Egl::~Egl() {
  if (display_ == EGL_NO_DISPLAY)
    return;
  if (context_ != EGL_NO_CONTEXT) {
    if (eglGetCurrentContext() == context_)
      eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    eglDestroyContext(display_, context_);
  }
  // Without reference tracking the display is shared with every other user
  // of this device in the process and must stay initialized.
  if (trackedReferences_)
    eglTerminate(display_);
}

void Egl::makeCurrent() const {
  if (eglGetCurrentContext() != context_)
    eglMakeCurrent(display_, EGL_NO_SURFACE, EGL_NO_SURFACE, context_);
}

Egl::Current::Current(const Egl &egl)
    : display_(eglGetCurrentDisplay()), context_(eglGetCurrentContext()),
      draw_(eglGetCurrentSurface(EGL_DRAW)),
      read_(eglGetCurrentSurface(EGL_READ)) {
  egl.makeCurrent();
}

Egl::Current::~Current() {
  if (context_ == eglGetCurrentContext())
    return;
  if (display_ == EGL_NO_DISPLAY)
    eglMakeCurrent(eglGetCurrentDisplay(), EGL_NO_SURFACE, EGL_NO_SURFACE,
                   EGL_NO_CONTEXT);
  else
    eglMakeCurrent(display_, draw_, read_, context_);
}

bool Egl::externalOnly(std::uint32_t format, std::uint64_t modifier) const {
  return externalOnly_.contains(format, modifier);
}

EGLImageKHR Egl::createImage(const gfx::Dmabuf &dmabuf) const {
  static constexpr EGLint kPlane[4][5] = {
      {EGL_DMA_BUF_PLANE0_FD_EXT, EGL_DMA_BUF_PLANE0_OFFSET_EXT,
       EGL_DMA_BUF_PLANE0_PITCH_EXT, EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT,
       EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT},
      {EGL_DMA_BUF_PLANE1_FD_EXT, EGL_DMA_BUF_PLANE1_OFFSET_EXT,
       EGL_DMA_BUF_PLANE1_PITCH_EXT, EGL_DMA_BUF_PLANE1_MODIFIER_LO_EXT,
       EGL_DMA_BUF_PLANE1_MODIFIER_HI_EXT},
      {EGL_DMA_BUF_PLANE2_FD_EXT, EGL_DMA_BUF_PLANE2_OFFSET_EXT,
       EGL_DMA_BUF_PLANE2_PITCH_EXT, EGL_DMA_BUF_PLANE2_MODIFIER_LO_EXT,
       EGL_DMA_BUF_PLANE2_MODIFIER_HI_EXT},
      {EGL_DMA_BUF_PLANE3_FD_EXT, EGL_DMA_BUF_PLANE3_OFFSET_EXT,
       EGL_DMA_BUF_PLANE3_PITCH_EXT, EGL_DMA_BUF_PLANE3_MODIFIER_LO_EXT,
       EGL_DMA_BUF_PLANE3_MODIFIER_HI_EXT}};
  const bool explicitModifier = dmabuf.modifier != DRM_FORMAT_MOD_INVALID;
  if (explicitModifier && !importModifiers_)
    return EGL_NO_IMAGE_KHR;
  std::vector<EGLint> attributes{EGL_WIDTH,
                                 dmabuf.width,
                                 EGL_HEIGHT,
                                 dmabuf.height,
                                 EGL_LINUX_DRM_FOURCC_EXT,
                                 static_cast<EGLint>(dmabuf.format),
                                 EGL_IMAGE_PRESERVED_KHR,
                                 EGL_TRUE};
  for (int i = 0; i < dmabuf.planeCount; ++i) {
    attributes.insert(attributes.end(),
                      {kPlane[i][0], dmabuf.planes[i].fd.get(), kPlane[i][1],
                       static_cast<EGLint>(dmabuf.planes[i].offset),
                       kPlane[i][2],
                       static_cast<EGLint>(dmabuf.planes[i].stride)});
    if (explicitModifier)
      attributes.insert(
          attributes.end(),
          {kPlane[i][3], static_cast<EGLint>(dmabuf.modifier & 0xffffffff),
           kPlane[i][4], static_cast<EGLint>(dmabuf.modifier >> 32)});
  }
  attributes.push_back(EGL_NONE);
  EGLImageKHR image =
      procs_->createImage(display_, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT,
                          nullptr, attributes.data());
  if (image == EGL_NO_IMAGE_KHR)
    logWarning("EGL: dmabuf import failed (%s).", eglErrorName(eglGetError()));
  return image;
}

void Egl::destroyImage(EGLImageKHR image) const {
  if (image != EGL_NO_IMAGE_KHR)
    procs_->destroyImage(display_, image);
}

void Egl::imageTargetTexture(GLenum target, EGLImageKHR image) const {
  procs_->imageTargetTexture(target, image);
}

void Egl::imageTargetRenderbuffer(EGLImageKHR image) const {
  procs_->imageTargetRenderbuffer(GL_RENDERBUFFER, image);
}

UniqueFd Egl::createFence() const {
  if (!capabilities_.nativeFences) {
    // No sync file to hand on: the commands are done when this returns.
    glFinish();
    return {};
  }
  EGLSyncKHR sync =
      procs_->createSync(display_, EGL_SYNC_NATIVE_FENCE_ANDROID, nullptr);
  if (sync == EGL_NO_SYNC_KHR)
    return {};
  // The fence fd exists only once the commands reach the driver.
  glFlush();
  UniqueFd fence(procs_->dupNativeFence(display_, sync));
  procs_->destroySync(display_, sync);
  return fence;
}

bool Egl::waitFence(UniqueFd syncFile) const {
  if (!capabilities_.nativeFences) {
    // The GPU cannot wait for it: wait here until it signals.
    pollfd fence{syncFile.get(), POLLIN, 0};
    int result;
    do
      result = poll(&fence, 1, -1);
    while (result < 0 && errno == EINTR);
    return result > 0;
  }
  const EGLint attributes[] = {EGL_SYNC_NATIVE_FENCE_FD_ANDROID, syncFile.get(),
                               EGL_NONE};
  EGLSyncKHR sync =
      procs_->createSync(display_, EGL_SYNC_NATIVE_FENCE_ANDROID, attributes);
  if (sync == EGL_NO_SYNC_KHR)
    return false;
  syncFile.release(); // the sync owns it now
  const bool waited = procs_->waitSync(display_, sync, 0) == EGL_TRUE;
  procs_->destroySync(display_, sync);
  return waited;
}

bool Egl::lost() const {
  if (!resetNotification_)
    return false;
  const GLenum status = procs_->resetStatus ? procs_->resetStatus()
                                            : glGetGraphicsResetStatus();
  return status != GL_NO_ERROR;
}

} // namespace kwx::render::gles
