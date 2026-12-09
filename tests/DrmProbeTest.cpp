// Read-only: enumerates KMS without DRM master, never commits.
#include "Check.hpp"

#include "krakenwx/wayland/platform/drm/Drm.hpp"

#include <drm_fourcc.h>
#include <xf86drm.h>

#include <fcntl.h>

#include <cstdio>
#include <string>

using namespace kwx;
using namespace kwx::wayland;

int main() {
  auto loop = EventLoop::create();
  int probed = 0;
  for (int card = 0; card < 8; ++card) {
    const std::string path = "/dev/dri/card" + std::to_string(card);
    UniqueFd fd(open(path.c_str(), O_RDWR | O_CLOEXEC));
    if (!fd)
      continue;
    // With no master around, the first opener becomes it: give it back.
    if (drmIsMaster(fd.get()))
      drmDropMaster(fd.get());
    auto platform = drm::Platform::create(*loop, std::move(fd));
    if (!platform)
      continue;
    KWX_CHECK(!drmIsMaster(platform->fd()));
    int announced = 0;
    auto added = platform->newOutput.connect([&](Output &) { ++announced; });
    KWX_CHECK(platform->start());
    const auto outputs = platform->outputs();
    KWX_CHECK(announced == static_cast<int>(outputs.size()));
    for (Output *output : outputs) {
      ++probed;
      KWX_CHECK(!output->name().empty() && !output->modes().empty());
      KWX_CHECK(output->formats().find(DRM_FORMAT_XRGB8888));
      int preferred = 0;
      for (const Mode &mode : output->modes()) {
        KWX_CHECK(mode.width > 0 && mode.height > 0 && mode.refresh > 1000);
        preferred += mode.preferred;
      }
      const Mode &first = output->modes().front();
      const auto &caps = output->capabilities();
      std::printf("%s: %s, %d modes (%dx%d@%.3f), %dx%d mm, vrr %d tearing "
                  "%d hdr %d (%.0f nits) cursor %d gamma %d ctm %d\n",
                  output->name().c_str(), output->description().c_str(),
                  static_cast<int>(output->modes().size()), first.width,
                  first.height, first.refresh / 1000.0, output->physicalWidth(),
                  output->physicalHeight(), caps.adaptiveSync, caps.tearing,
                  caps.hdr, static_cast<double>(output->maxLuminance()),
                  caps.cursorPlane, caps.gamma, caps.colorMatrix);
      KWX_CHECK(preferred <= 1 || output->modes().size() > 1);
      KWX_CHECK(!output->enabled());
    }
  }
  if (!probed)
    std::fprintf(stderr, "no connected displays, nothing probed\n");
}
