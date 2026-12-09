#include "Check.hpp"

#include "krakenwx/gfx/CursorTheme.hpp"
#include "krakenwx/wayland/output/Cursor.hpp"

#include <drm_fourcc.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace kwx;
using namespace kwx::wayland;

namespace {

struct Frame {
  int size;
  int hotspot;
  std::uint32_t pixel;
  int delay = 0;
};

// An XCursor file with one image per frame.
void writeCursor(const std::filesystem::path &path,
                 const std::vector<Frame> &frames) {
  std::vector<std::uint32_t> words = {
      0x72756358, 16, 0x10000, static_cast<std::uint32_t>(frames.size())};
  std::uint32_t position = 16 + 12 * static_cast<std::uint32_t>(frames.size());
  for (const Frame &frame : frames) {
    words.insert(
        words.end(),
        {0xfffd0002, static_cast<std::uint32_t>(frame.size), position});
    position += 36 + 4 * frame.size * frame.size;
  }
  for (const Frame &frame : frames) {
    const auto size = static_cast<std::uint32_t>(frame.size);
    words.insert(words.end(), {36, 0xfffd0002, size, 1, size, size,
                               static_cast<std::uint32_t>(frame.hotspot),
                               static_cast<std::uint32_t>(frame.hotspot),
                               static_cast<std::uint32_t>(frame.delay)});
    words.insert(words.end(), size * size, frame.pixel);
  }
  std::filesystem::create_directories(path.parent_path());
  std::ofstream(path, std::ios::binary)
      .write(reinterpret_cast<const char *>(words.data()),
             static_cast<std::streamsize>(words.size() * 4));
}

// An output with or without a cursor plane of any size, recording what it is
// given.
class PlaneOutput final : public Output {
public:
  explicit PlaneOutput(bool plane) {
    name_ = plane ? "PLANE-1" : "DRAWN-1";
    modes_ = {{200, 100, 60000, true}};
    capabilities_.cursorPlane = plane;
  }
  bool test(const OutputState &) override { return true; }
  bool commit(const OutputState &state) override {
    applied(state);
    return true;
  }
  void scheduleFrame() override {}
  bool setCursor(std::shared_ptr<gfx::Buffer> buffer, int hotspotX,
                 int hotspotY) override {
    cursor = std::move(buffer);
    hotspot = {hotspotX, hotspotY};
    return true;
  }
  void moveCursor(int x, int y) override { at = {x, y}; }

  std::shared_ptr<gfx::Buffer> cursor;
  std::array<int, 2> hotspot{};
  std::array<int, 2> at{};
};

} // namespace

int main() {
  // A theme inheriting another, in the test's own runtime directory.
  const std::filesystem::path icons =
      std::filesystem::path(std::getenv("XDG_RUNTIME_DIR")) / "cursor-icons";
  std::filesystem::remove_all(icons);
  writeCursor(icons / "base/cursors/left_ptr",
              {{24, 2, 0xff0000ff}, {48, 4, 0xff00ff00}});
  writeCursor(icons / "base/cursors/watch",
              {{24, 12, 0xffffffff, 100}, {24, 12, 0xff000000, 100}});
  std::filesystem::create_directories(icons / "mine/cursors");
  std::ofstream(icons / "mine/index.theme")
      << "[Icon Theme]\nName=Mine\nInherits=base\n";
  setenv("XCURSOR_PATH", icons.c_str(), 1);

  gfx::CursorTheme theme("mine", 40);
  // A CSS name found through its X name, at the nearest size.
  const auto &arrow = theme.find("default");
  KWX_CHECK(arrow.size() == 1 && arrow[0].nominal == 48 &&
            arrow[0].buffer->width() == 48 && arrow[0].hotspotX == 4);
  KWX_CHECK(theme.find("missing").empty());
  const auto &wait = theme.find("wait");
  KWX_CHECK(wait.size() == 2);
  KWX_CHECK(gfx::CursorTheme::frameAt(wait, std::chrono::milliseconds(150)) ==
            &wait[1]);
  KWX_CHECK(gfx::CursorTheme::frameAt(wait, std::chrono::milliseconds(250)) ==
            &wait[0]);

  auto loop = EventLoop::create();
  auto device = gfx::Device::openRenderNode();
  KWX_CHECK(device);
  scene::Scene scene;
  scene::Output drawn(scene);
  drawn.setSize(200, 100);
  scene::Output planed(scene);
  planed.setSize(200, 100);
  planed.setPosition(200, 0);

  // A tree left out of one output: not collected there, nor damaging it.
  scene::Tree other(scene.root());
  scene::RectNode rect(other, 10, 10, {1, 1, 1, 1});
  rect.setPosition(5, 5);
  planed.setExcluded(&other);
  drawn.painted();
  planed.painted();
  rect.setColor({0, 1, 0, 1});
  KWX_CHECK(drawn.needsFrame() && !planed.needsFrame());
  KWX_CHECK(planed.collect().empty() && drawn.collect().size() == 1);
  planed.setExcluded(nullptr);

  // On an output without a plane it is drawn in the scene.
  Cursor cursor(*loop, scene, *device);
  PlaneOutput plane(true);
  PlaneOutput noPlane(false);
  cursor.setTheme("mine", 24);
  cursor.showNamed("default");
  cursor.moveTo(50, 40);
  KWX_CHECK(cursor.tree().enabled());
  cursor.addOutput(noPlane, drawn);
  cursor.addOutput(plane, planed);
  const auto image = drawn.collect();
  KWX_CHECK(!image.empty() && image.back().bounds == Rect(48, 38, 24, 24));

  // On the plane output it is a linear dmabuf copy at the cursor's place,
  // and the scene leaves it out there.
  if (plane.cursor) {
    KWX_CHECK(plane.cursor->dmabuf() && plane.cursor->width() == 24 &&
              plane.hotspot == (std::array<int, 2>{2, 2}));
    KWX_CHECK(planed.excluded() == &cursor.tree());
    cursor.moveTo(250, 30);
    KWX_CHECK(plane.at == (std::array<int, 2>{50, 30}));
  } else {
    std::fprintf(stderr,
                 "no linear scanout buffers here: plane path skipped\n");
  }

  // 1.5 times as large: no theme image of 36 pixels, so the nearest (24) is
  // drawn scaled on both.
  cursor.setMagnification(1.5);
  KWX_CHECK(!plane.cursor && planed.excluded() == nullptr);
  cursor.moveTo(50, 40);
  const auto large = drawn.collect();
  KWX_CHECK(!large.empty() && large.back().bounds == Rect(47, 37, 36, 36));

  cursor.hide();
  KWX_CHECK(!cursor.tree().enabled() && drawn.collect().size() == 1);
  std::filesystem::remove_all(icons);
}
