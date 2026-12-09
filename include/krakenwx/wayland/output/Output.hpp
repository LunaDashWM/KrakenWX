#pragma once

#include "krakenwx/anim/Animator.hpp"
#include "krakenwx/core/Matrix.hpp"
#include "krakenwx/core/Region.hpp"
#include "krakenwx/core/Signal.hpp"
#include "krakenwx/gfx/Buffer.hpp"
#include "krakenwx/gfx/Format.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace kwx::wayland {

struct Mode {
  int width = 0;
  int height = 0;
  // Millihertz.
  int refresh = 0;
  bool preferred = false;
  friend bool operator==(const Mode &, const Mode &) = default;
};

enum class PresentMode {
  Vsync,
  // Flips as soon as a frame is ready, tearing (fullscreen games).
  Tearing,
  // Variable refresh rate: the display waits for the frame.
  Adaptive,
};

// HDR10 static metadata (CTA-861.3), in CIE 1931 xy and nits.
struct HdrMetadata {
  std::array<float, 8> primaries{}; // red, green, blue, white: x, y each
  float maxLuminance = 0;
  float minLuminance = 0;
  float maxContentLight = 0;
  float maxFrameAverageLight = 0;
  friend bool operator==(const HdrMetadata &, const HdrMetadata &) = default;
};

enum class Colorimetry { Default, Bt2020 };
enum class ContentType { None, Graphics, Photo, Video, Game };

// A change to an output, applied as a whole or not at all. Only the fields
// set are changed.
class OutputState {
public:
  enum Field : std::uint32_t {
    Enabled = 1 << 0,
    ModeField = 1 << 1,
    BufferField = 1 << 2,
    PresentModeField = 1 << 3,
    FormatField = 1 << 4,
    HdrField = 1 << 5,
    ColorimetryField = 1 << 6,
    GammaField = 1 << 7,
    ColorMatrixField = 1 << 8,
    MaxBpcField = 1 << 9,
    ContentTypeField = 1 << 10,
  };

  bool has(Field field) const { return fields_ & field; }
  std::uint32_t fields() const { return fields_; }

  void setEnabled(bool enabled) { set(Enabled, enabled_, enabled); }
  void setMode(const Mode &mode) { set(ModeField, mode_, mode); }
  // A frame to show; `damage` (buffer pixels) helps panels with self
  // refresh. `fence` signals when rendering into it is done.
  void setBuffer(gfx::BufferLock buffer, Region damage, UniqueFd fence = {});
  void setPresentMode(PresentMode mode) {
    set(PresentModeField, presentMode_, mode);
  }
  // DRM fourcc of the frames that will follow.
  void setFormat(std::uint32_t format) { set(FormatField, format_, format); }
  // HDR10 (PQ) output with this metadata; nullopt for SDR.
  void setHdr(std::optional<HdrMetadata> hdr) { set(HdrField, hdr_, hdr); }
  void setColorimetry(Colorimetry colorimetry) {
    set(ColorimetryField, colorimetry_, colorimetry);
  }
  // Red, green and blue ramps of equal size, concatenated; empty for none.
  void setGamma(std::vector<std::uint16_t> lut) {
    set(GammaField, gamma_, std::move(lut));
  }
  // Applied by the display engine to linear colour; nullopt for none.
  void setColorMatrix(std::optional<Mat3> matrix) {
    set(ColorMatrixField, colorMatrix_, matrix);
  }
  void setMaxBpc(int bits) { set(MaxBpcField, maxBpc_, bits); }
  void setContentType(ContentType type) {
    set(ContentTypeField, contentType_, type);
  }

  bool enabled() const { return enabled_; }
  const Mode &mode() const { return mode_; }
  const gfx::BufferLock &buffer() const { return buffer_; }
  const Region &damage() const { return damage_; }
  const UniqueFd &fence() const { return fence_; }
  PresentMode presentMode() const { return presentMode_; }
  std::uint32_t format() const { return format_; }
  const std::optional<HdrMetadata> &hdr() const { return hdr_; }
  Colorimetry colorimetry() const { return colorimetry_; }
  const std::vector<std::uint16_t> &gamma() const { return gamma_; }
  const std::optional<Mat3> &colorMatrix() const { return colorMatrix_; }
  int maxBpc() const { return maxBpc_; }
  ContentType contentType() const { return contentType_; }

private:
  template <typename T, typename V> void set(Field field, T &to, V &&value) {
    to = std::forward<V>(value);
    fields_ |= field;
  }

  std::uint32_t fields_ = 0;
  bool enabled_ = false;
  Mode mode_;
  gfx::BufferLock buffer_;
  Region damage_;
  UniqueFd fence_;
  PresentMode presentMode_ = PresentMode::Vsync;
  std::uint32_t format_ = 0;
  std::optional<HdrMetadata> hdr_;
  Colorimetry colorimetry_ = Colorimetry::Default;
  std::vector<std::uint16_t> gamma_;
  std::optional<Mat3> colorMatrix_;
  int maxBpc_ = 0;
  ContentType contentType_ = ContentType::None;
};

// A frame reached the screen (or was dropped).
struct Presentation {
  anim::Time when;
  std::uint64_t sequence = 0;
  // 0 when the output has no fixed refresh (VRR, nested).
  std::chrono::nanoseconds refresh{0};
  bool presented = true;
  bool vsync = false;
  bool hardwareClock = false;
  bool hardwareCompletion = false;
  bool zeroCopy = false;
};

struct OutputCapabilities {
  bool adaptiveSync = false;
  bool tearing = false;
  bool hdr = false;
  bool cursorPlane = false;
  // The size of cursor plane buffers; 0 for any.
  int cursorWidth = 0;
  int cursorHeight = 0;
  bool gamma = false;
  bool colorMatrix = false;
};

// A display, or a window of a host compositor in nested sessions.
class Output {
public:
  virtual ~Output();
  Output(const Output &) = delete;
  Output &operator=(const Output &) = delete;

  const std::string &name() const { return name_; }
  const std::string &description() const { return description_; }
  const std::string &make() const { return make_; }
  const std::string &model() const { return model_; }
  const std::string &serial() const { return serial_; }
  // Millimetres; 0 when unknown.
  int physicalWidth() const { return physicalWidth_; }
  int physicalHeight() const { return physicalHeight_; }
  const std::vector<Mode> &modes() const { return modes_; }
  const OutputCapabilities &capabilities() const { return capabilities_; }
  // Formats and modifiers its primary plane scans out.
  const gfx::FormatSet &formats() const { return formats_; }
  // What its display reports about HDR (EDID): peak luminance in nits, 0
  // when it does not support HDR10.
  float maxLuminance() const { return maxLuminance_; }

  // What is on screen now.
  bool enabled() const { return current_.enabled; }
  const Mode &mode() const { return current_.mode; }
  PresentMode presentMode() const { return current_.presentMode; }
  std::uint32_t format() const { return current_.format; }

  // Whether `state` could be committed now.
  virtual bool test(const OutputState &state) = 0;
  // Applies `state`. A buffer in it shows at the next refresh (or at once
  // when tearing); `presented` follows.
  virtual bool commit(const OutputState &state) = 0;
  // Asks for `frame` when it is time to render the next frame.
  virtual void scheduleFrame() = 0;
  // A hardware cursor; false when there is none (draw it in the scene).
  virtual bool setCursor(std::shared_ptr<gfx::Buffer> buffer, int hotspotX,
                         int hotspotY);
  virtual void moveCursor(int x, int y);

  // When a frame committed now would reach the screen: what animations are
  // evaluated at.
  anim::Time predictPresentation() const;
  // Modifiers it scans out `format` with that `renderable` can also render.
  std::vector<std::uint64_t>
  scanoutModifiers(std::uint32_t format,
                   const gfx::FormatSet &renderable) const;

  Signal<> frame;
  Signal<const Presentation &> presented;
  // The output asks to be configured again (a nested window was resized, a
  // display was hot-plugged with new modes).
  Signal<> needsConfiguration;
  Signal<> destroying;

protected:
  Output() = default;
  // Records what is on screen after a successful commit.
  void applied(const OutputState &state);
  // Records a presentation and emits `presented`.
  void present(const Presentation &presentation);

  std::string name_;
  std::string description_;
  std::string make_;
  std::string model_;
  std::string serial_;
  int physicalWidth_ = 0;
  int physicalHeight_ = 0;
  std::vector<Mode> modes_;
  OutputCapabilities capabilities_;
  gfx::FormatSet formats_;
  float maxLuminance_ = 0;

private:
  struct Current {
    bool enabled = false;
    Mode mode;
    PresentMode presentMode = PresentMode::Vsync;
    std::uint32_t format = 0;
  };
  Current current_;
  anim::Time lastPresentation_{};
  std::chrono::nanoseconds refresh_{0};
};

} // namespace kwx::wayland
