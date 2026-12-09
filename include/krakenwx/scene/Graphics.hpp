#pragma once

#include "krakenwx/core/UniqueFd.hpp"
#include "krakenwx/gfx/Device.hpp"
#include "krakenwx/render/Types.hpp"
#include "krakenwx/scene/Scene.hpp"

#include <memory>
#include <optional>

namespace kwx::scene {

// A renderer and its Painter, with the API chosen at run time.
class Graphics {
public:
  enum class Api { Gles, Vulkan };

  // nullptr when `api` cannot run on `device`.
  static std::unique_ptr<Graphics> create(gfx::Device &device, Api api);
  virtual ~Graphics() = default;
  Graphics(const Graphics &) = delete;
  Graphics &operator=(const Graphics &) = delete;

  virtual Api api() const = 0;
  // Dmabufs it can sample, and those it can render into.
  virtual const gfx::FormatSet &textureFormats() const = 0;
  virtual const gfx::FormatSet &renderFormats() const = 0;
  // Imports `buffer` for sampling; false when it cannot be (what
  // LinuxDmabuf checks new client buffers with).
  virtual bool canSample(const std::shared_ptr<gfx::Buffer> &buffer) = 0;
  // See Painter.
  virtual void setBackground(const render::Color &color) = 0;
  virtual std::optional<UniqueFd>
  paint(Output &output, const gfx::BufferLock &target, int age) = 0;
  virtual bool capture(const Node &node, gfx::MemoryBuffer &into) = 0;
  virtual bool read(Output &output, gfx::MemoryBuffer &into) = 0;

protected:
  Graphics() = default;
};

} // namespace kwx::scene
