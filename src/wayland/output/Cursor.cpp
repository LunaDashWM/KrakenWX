#include "krakenwx/wayland/output/Cursor.hpp"

#include <drm_fourcc.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace kwx::wayland {

namespace {

constexpr std::uint64_t kLinear[] = {DRM_FORMAT_MOD_LINEAR};

} // namespace

Cursor::Cursor(EventLoop &loop, scene::Scene &scene, gfx::Device &device)
    : loop_(loop), device_(device), tree_(scene.root()), node_(tree_) {
  tree_.setEnabled(false);
  // Never what the pointer points at.
  tree_.setInput(false);
}

Cursor::~Cursor() {
  for (const auto &shown : shown_) {
    shown->output->setCursor(nullptr, 0, 0);
    shown->scene->setExcluded(nullptr);
  }
}

void Cursor::addOutput(Output &output, scene::Output &shown) {
  auto entry = std::make_unique<Shown>();
  entry->output = &output;
  entry->scene = &shown;
  Shown *raw = entry.get();
  entry->destroying = output.destroying.connect([this, raw] {
    std::erase_if(shown_, [raw](const auto &s) { return s.get() == raw; });
  });
  shown_.push_back(std::move(entry));
  refresh();
}

void Cursor::outputsChanged() { refresh(); }

void Cursor::moveTo(double x, double y) {
  if (x == x_ && y == y_)
    return;
  x_ = x;
  y_ = y;
  place();
}

void Cursor::setTheme(std::string name, int size) {
  if (name == themeName_ && size == size_)
    return;
  themeName_ = std::move(name);
  size_ = std::max(1, size);
  frames_ = nullptr;
  themes_.clear();
  if (kind_ == Kind::Named)
    refresh();
}

void Cursor::setMagnification(double factor) {
  factor = std::max(1.0, factor);
  if (factor == magnification_)
    return;
  magnification_ = factor;
  if (kind_ == Kind::Named)
    refresh();
}

void Cursor::showNamed(std::string name) {
  if (kind_ == Kind::Named && name == name_)
    return;
  surfaceCommitted_.disconnect();
  surfaceDestroying_.disconnect();
  surfaceTree_.reset();
  surface_ = nullptr;
  kind_ = Kind::Named;
  name_ = std::move(name);
  animationStart_ = anim::Clock::now();
  refresh();
}

void Cursor::showSurface(Surface &surface, int hotspotX, int hotspotY) {
  hotspotX_ = hotspotX;
  hotspotY_ = hotspotY;
  if (kind_ != Kind::Surface || surface_ != &surface) {
    animation_.reset();
    kind_ = Kind::Surface;
    surface_ = &surface;
    surfaceTree_ = std::make_unique<SurfaceTree>(surface, tree_);
    surfaceCommitted_ = surface.committed.connect([this] { refresh(); });
    surfaceDestroying_ = surface.destroying.connect([this] { hide(); });
  }
  refresh();
}

void Cursor::hide() {
  surfaceCommitted_.disconnect();
  surfaceDestroying_.disconnect();
  surfaceTree_.reset();
  surface_ = nullptr;
  animation_.reset();
  kind_ = Kind::Hidden;
  refresh();
}

const std::vector<gfx::CursorImage> &Cursor::named(int pixelSize) {
  auto &theme = themes_[pixelSize];
  if (!theme)
    theme = std::make_unique<gfx::CursorTheme>(themeName_, pixelSize);
  const auto &frames = theme->find(name_);
  return frames.empty() ? theme->find("default") : frames;
}

std::optional<Cursor::Image> Cursor::imageAt(float scale) {
  if (kind_ == Kind::Surface) {
    const auto &buffer = surface_->buffer();
    const int surfaceScale = std::max(1, surface_->current().scale);
    if (!buffer)
      return std::nullopt;
    return Image{buffer,
                 hotspotX_ * surfaceScale,
                 hotspotY_ * surfaceScale,
                 static_cast<double>(buffer->width()) / surfaceScale,
                 static_cast<double>(buffer->height()) / surfaceScale,
                 surfaceScale == scale &&
                     surface_->current().transform == Transform::Normal &&
                     !surface_->current().viewportSource &&
                     !surface_->current().viewportWidth};
  }
  const double size = size_ * magnification_;
  const int pixelSize = static_cast<int>(std::lround(size * scale));
  const auto &frames = named(pixelSize);
  const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
      anim::Clock::now() - animationStart_);
  frames_ = &frames;
  const gfx::CursorImage *frame = gfx::CursorTheme::frameAt(frames, elapsed);
  if (!frame || frame->nominal <= 0)
    return std::nullopt;
  // Layout units per image pixel.
  const double unit = size / frame->nominal;
  return Image{frame->buffer,
               frame->hotspotX,
               frame->hotspotY,
               frame->buffer->width() * unit,
               frame->buffer->height() * unit,
               frame->nominal == pixelSize};
}

void Cursor::refresh() {
  animation_.reset();
  if (kind_ == Kind::Hidden) {
    tree_.setEnabled(false);
    for (const auto &shown : shown_) {
      shown->output->setCursor(nullptr, 0, 0);
      shown->plane = false;
      shown->scene->setExcluded(nullptr);
    }
    return;
  }
  // The scene's copy is drawn for the sharpest output that draws it.
  float sceneScale = 0;
  for (const auto &shown : shown_) {
    const auto image = imageAt(shown->scene->scale());
    shown->plane = image && putOnPlane(*shown, *image);
    if (!shown->plane) {
      shown->output->setCursor(nullptr, 0, 0);
      sceneScale = std::max(sceneScale, shown->scene->scale());
    }
    shown->scene->setExcluded(shown->plane ? &tree_ : nullptr);
  }
  tree_.setEnabled(sceneScale > 0 || shown_.empty());
  if (kind_ == Kind::Named) {
    const auto image = imageAt(sceneScale > 0 ? sceneScale : 1);
    if (image) {
      node_.setBuffer(image->buffer);
      const double unit = image->width / image->buffer->width();
      node_.setSize(static_cast<float>(image->width),
                    static_cast<float>(image->height));
      node_.setSource({});
      hotspotX_ = static_cast<int>(std::lround(image->hotspotX * unit));
      hotspotY_ = static_cast<int>(std::lround(image->hotspotY * unit));
    } else {
      node_.setBuffer(nullptr);
    }
    node_.setEnabled(true);
    scheduleAnimation();
  } else {
    node_.setEnabled(false);
    // Drawn only on planes: nothing in the scene sends its frame callbacks.
    if (sceneScale == 0)
      surface_->sendFrameDone(static_cast<std::uint32_t>(
          std::chrono::duration_cast<std::chrono::milliseconds>(
              anim::Clock::now().time_since_epoch())
              .count()));
  }
  place();
}

bool Cursor::putOnPlane(Shown &shown, const Image &image) {
  const OutputCapabilities &capabilities = shown.output->capabilities();
  if (!capabilities.cursorPlane || !image.exact)
    return false;
  const int width = capabilities.cursorWidth ? capabilities.cursorWidth
                                             : image.buffer->width();
  const int height = capabilities.cursorHeight ? capabilities.cursorHeight
                                               : image.buffer->height();
  if (image.buffer->width() > width || image.buffer->height() > height)
    return false;
  // Planes scan out dmabufs: copy the pixels into a linear one.
  auto source = image.buffer->beginAccess();
  if (!source)
    return false;
  bool copied = false;
  auto target =
      source->format == DRM_FORMAT_ARGB8888
          ? device_.allocate(width, height, DRM_FORMAT_ARGB8888, kLinear,
                             gfx::Device::Linear | gfx::Device::Scanout)
          : nullptr;
  if (target) {
    if (auto pixels = target->beginAccess()) {
      for (int row = 0; row < height; ++row) {
        auto *line = static_cast<std::uint8_t *>(pixels->data) +
                     static_cast<std::size_t>(row) * pixels->stride;
        std::memset(line, 0, static_cast<std::size_t>(width) * 4);
        if (row < image.buffer->height())
          std::memcpy(line,
                      static_cast<const std::uint8_t *>(source->data) +
                          static_cast<std::size_t>(row) * source->stride,
                      static_cast<std::size_t>(image.buffer->width()) * 4);
      }
      target->endAccess();
      copied = true;
    }
  }
  image.buffer->endAccess();
  return copied && shown.output->setCursor(std::move(target), image.hotspotX,
                                           image.hotspotY);
}

void Cursor::place() {
  // Hotspots are in layout units here.
  const auto left = static_cast<float>(x_ - hotspotX_);
  const auto top = static_cast<float>(y_ - hotspotY_);
  if (surfaceTree_)
    surfaceTree_->tree().setPosition(left, top);
  node_.setPosition(left, top);
  for (const auto &shown : shown_) {
    if (!shown->plane)
      continue;
    const auto at = shown->scene->layoutToBuffer().plane().apply(
        static_cast<float>(x_), static_cast<float>(y_));
    shown->output->moveCursor(static_cast<int>(std::lround(at[0])),
                              static_cast<int>(std::lround(at[1])));
  }
}

void Cursor::scheduleAnimation() {
  if (!frames_ || frames_->size() < 2)
    return;
  const auto &frames = *frames_;
  std::chrono::milliseconds loop{0};
  for (const auto &frame : frames)
    loop += frame.delay;
  if (loop.count() <= 0)
    return;
  // Wake when the current frame ends.
  auto into = std::chrono::duration_cast<std::chrono::milliseconds>(
                  anim::Clock::now() - animationStart_) %
              loop;
  std::chrono::milliseconds next{0};
  for (const auto &frame : frames) {
    next += frame.delay;
    if (into < next)
      break;
  }
  animation_ = loop_.timer([this] { refresh(); });
  if (animation_)
    animation_->armAfter(next - into);
}

} // namespace kwx::wayland
