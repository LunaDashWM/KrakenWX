#pragma once

#include "krakenwx/core/Region.hpp"
#include "krakenwx/gfx/Buffer.hpp"
#include "krakenwx/gfx/Device.hpp"
#include "krakenwx/gfx/Format.hpp"
#include "krakenwx/render/Types.hpp"

#include <vulkan/vulkan.h>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <vector>

struct shaderc_compiler;

namespace kwx::render::vulkan {

class Renderer;

// Something to sample: an imported dmabuf, uploaded pixels, or an offscreen
// layer the renderer draws into.
class Texture {
public:
  ~Texture();
  Texture(const Texture &) = delete;
  Texture &operator=(const Texture &) = delete;

  int width() const { return width_; }
  int height() const { return height_; }
  bool alpha() const { return alpha_; }
  // Every texture can feed effects.
  bool external() const { return false; }

private:
  friend Renderer;
  friend class Pass;
  Texture(Renderer &renderer, int width, int height, bool alpha)
      : renderer_(renderer), width_(width), height_(height), alpha_(alpha) {}

  Renderer &renderer_;
  int width_;
  int height_;
  bool alpha_;
  VkFormat format_ = VK_FORMAT_UNDEFINED;
  VkImage image_ = VK_NULL_HANDLE;
  VkDeviceMemory memory_ = VK_NULL_HANDLE;
  VkImageView view_ = VK_NULL_HANDLE;
  // Owned images: their current layout. Dmabufs: shared with other queues.
  VkImageLayout layout_ = VK_IMAGE_LAYOUT_UNDEFINED;
  bool foreign_ = false;
  bool transitioned_ = false;
  // A dmabuf's planes, for implicit synchronization.
  gfx::Dmabuf dmabuf_;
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
  Effect(Renderer &renderer, VkShaderModule module)
      : renderer_(renderer), module_(module) {}

  Renderer &renderer_;
  VkShaderModule module_;
};

// Draws into one target. Every draw is clipped to the damage given at begin().
class Pass {
public:
  Pass(Pass &&other) noexcept;
  Pass(const Pass &) = delete;
  Pass &operator=(const Pass &) = delete;
  ~Pass();

  explicit operator bool() const { return target_ != nullptr; }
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
  // Copies pixels of the target into `into` (ABGR8888) at its origin. Waits
  // for the GPU.
  bool read(const Rect &rect, gfx::MemoryBuffer &into);
  // Ends the pass. The sync file signals when the GPU is done.
  UniqueFd submit();

private:
  friend Renderer;
  Pass(Renderer &renderer, Texture *target, const Region &damage);
  void startRecording();
  void beginRendering();
  void endRendering();
  void use(Texture &texture);
  void forEachDamage(const Mat3 &transform, auto &&draw);
  // Submits what was recorded; `release` hands dmabufs back to other queues.
  UniqueFd flush(bool release);

  Renderer *renderer_;
  Texture *target_;
  int width_ = 0;
  int height_ = 0;
  std::vector<Rect> damage_;
  std::optional<Rect> clip_;
  Mat3 projection_;
  VkCommandBuffer pre_ = VK_NULL_HANDLE;
  VkCommandBuffer main_ = VK_NULL_HANDLE;
  bool rendering_ = false;
  std::vector<Texture *> sampled_;
  std::vector<UniqueFd> waits_;
};

class Renderer {
public:
  static std::unique_ptr<Renderer> create(gfx::Device &device);
  ~Renderer();
  Renderer(const Renderer &) = delete;
  Renderer &operator=(const Renderer &) = delete;

  // Dmabufs it can sample, and those it can render into.
  const gfx::FormatSet &textureFormats() const { return textureFormats_; }
  const gfx::FormatSet &renderFormats() const { return renderFormats_; }

  // The texture of a buffer, kept until the buffer goes. Pixel buffers are
  // uploaded whole the first time; then upload() their damage.
  std::shared_ptr<Texture> texture(const std::shared_ptr<gfx::Buffer> &buffer);
  bool upload(Texture &texture, gfx::Buffer &buffer, const Region &damage);
  // An offscreen layer; `highPrecision` gives FP16 for linear composition.
  std::unique_ptr<Texture> createTexture(int width, int height,
                                         bool highPrecision);
  // Compiles an effect: GLSL defining `vec4 effect()` against the interface
  // in render/shaders/Effect.glsl. Null when it does not compile or the
  // device has too little push-constant space.
  std::unique_ptr<Effect> createEffect(std::string_view source);

  // A pass over a dmabuf (an output or capture buffer) or an offscreen layer.
  // Falsy when the target cannot be rendered into.
  Pass begin(const gfx::BufferLock &target, const Region &damage);
  Pass begin(Texture &target, const Region &damage);

  VkInstance instance() const { return instance_; }
  VkPhysicalDevice physicalDevice() const { return physical_; }
  VkDevice device() const { return device_; }
  VkQueue queue() const { return queue_; }
  std::uint32_t queueFamily() const { return queueFamily_; }

private:
  friend Texture;
  friend Effect;
  friend Pass;

  struct Procs;
  enum class Program { Texture, Rect, Encode, Effect };
  struct PipelineKey {
    Program program;
    VkFormat format;
    bool blend;
    VkShaderModule effect = VK_NULL_HANDLE;
    auto operator<=>(const PipelineKey &) const = default;
  };
  struct Imported {
    std::shared_ptr<Texture> texture;
    Signal<>::Connection destroyed;
  };
  struct Pending {
    std::uint64_t point;
    std::function<void()> release;
  };

  Renderer();
  bool initialize(gfx::Device &device);
  bool createInstance();
  bool pickDevice(gfx::Device &device);
  bool createDevice();
  bool createPipelineObjects();
  void queryFormats();
  VkPipeline pipeline(const PipelineKey &key);
  std::shared_ptr<Texture> importDmabuf(const gfx::Dmabuf &dmabuf,
                                        VkImageUsageFlags usage);
  bool createImage(Texture &texture, VkFormat format, VkImageUsageFlags usage);
  int memoryType(std::uint32_t bits, VkMemoryPropertyFlags flags) const;
  struct Staging {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    void *mapped = nullptr;
  };
  Staging createStaging(VkDeviceSize size, bool readback);
  void destroyStaging(const Staging &staging);
  VkCommandBuffer commandBuffer();
  // Submits command buffers, waiting on `waits` (sync files) and signalling
  // the timeline; returns the timeline point and, if `exportFence`, a sync
  // file of the submission.
  std::uint64_t submit(std::initializer_list<VkCommandBuffer> buffers,
                       std::vector<UniqueFd> waits, UniqueFd *exportFence);
  void whenDone(std::uint64_t point, std::function<void()> release);
  void waitIdle(std::uint64_t point);
  void collect();
  Texture *targetFor(const gfx::BufferLock &target);

  std::unique_ptr<Procs> procs_;
  VkInstance instance_ = VK_NULL_HANDLE;
  VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
  VkPhysicalDevice physical_ = VK_NULL_HANDLE;
  VkDevice device_ = VK_NULL_HANDLE;
  VkQueue queue_ = VK_NULL_HANDLE;
  std::uint32_t queueFamily_ = 0;
  VkPhysicalDeviceMemoryProperties memory_{};
  VkCommandPool commandPool_ = VK_NULL_HANDLE;
  std::vector<VkCommandBuffer> freeCommandBuffers_;
  VkSemaphore timeline_ = VK_NULL_HANDLE;
  std::uint64_t timelinePoint_ = 0;
  std::vector<Pending> pending_;
  VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
  VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
  VkSampler linear_ = VK_NULL_HANDLE;
  VkSampler nearest_ = VK_NULL_HANDLE;
  VkShaderModule quadVert_ = VK_NULL_HANDLE;
  VkShaderModule textureFrag_ = VK_NULL_HANDLE;
  VkShaderModule rectFrag_ = VK_NULL_HANDLE;
  VkShaderModule fullscreenVert_ = VK_NULL_HANDLE;
  VkShaderModule encodeFrag_ = VK_NULL_HANDLE;
  std::map<PipelineKey, VkPipeline> pipelines_;
  std::uint32_t pushConstantSize_ = 0;
  shaderc_compiler *compiler_ = nullptr;
  std::unique_ptr<Texture> blank_;
  gfx::FormatSet textureFormats_;
  gfx::FormatSet renderFormats_;
  std::unordered_map<gfx::Buffer *, Imported> imported_;
  std::unordered_map<gfx::Buffer *, Imported> targets_;
};

} // namespace kwx::render::vulkan
