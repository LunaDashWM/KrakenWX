#include "krakenwx/scene/Graphics.hpp"

#include "krakenwx/render/gles/Renderer.hpp"
#include "krakenwx/render/vulkan/Renderer.hpp"
#include "krakenwx/scene/Painter.hpp"

namespace kwx::scene {

namespace {

template <typename Renderer> class GraphicsOf final : public Graphics {
public:
  GraphicsOf(Api api, std::unique_ptr<Renderer> renderer)
      : api_(api), renderer_(std::move(renderer)), painter_(*renderer_) {}

  Api api() const override { return api_; }
  const gfx::FormatSet &textureFormats() const override {
    return renderer_->textureFormats();
  }
  const gfx::FormatSet &renderFormats() const override {
    return renderer_->renderFormats();
  }
  void setBackground(const render::Color &color) override {
    painter_.setBackground(color);
  }
  std::optional<UniqueFd> paint(Output &output, const gfx::BufferLock &target,
                                int age) override {
    return painter_.paint(output, target, age);
  }
  bool canSample(const std::shared_ptr<gfx::Buffer> &buffer) override {
    return renderer_->texture(buffer) != nullptr;
  }
  bool capture(const Node &node, gfx::MemoryBuffer &into) override {
    return painter_.capture(node, into);
  }
  bool read(Output &output, gfx::MemoryBuffer &into) override {
    return painter_.read(output, into);
  }

private:
  Api api_;
  std::unique_ptr<Renderer> renderer_;
  Painter<Renderer> painter_;
};

template <typename Renderer>
std::unique_ptr<Graphics> make(Graphics::Api api, gfx::Device &device) {
  auto renderer = Renderer::create(device);
  if (!renderer)
    return nullptr;
  return std::make_unique<GraphicsOf<Renderer>>(api, std::move(renderer));
}

} // namespace

std::unique_ptr<Graphics> Graphics::create(gfx::Device &device, Api api) {
  return api == Api::Vulkan ? make<render::vulkan::Renderer>(api, device)
                            : make<render::gles::Renderer>(api, device);
}

} // namespace kwx::scene
