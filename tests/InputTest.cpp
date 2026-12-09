// Uses a seat no device belongs to, so nothing is ever opened.
#include "Check.hpp"

#include "krakenwx/wayland/input/Input.hpp"
#include "krakenwx/wayland/seat/Seat.hpp"

#include <libudev.h>
#include <linux/input-event-codes.h>

using namespace kwx;
using namespace kwx::wayland;

int main() {
  Keyboard keyboard;
  KWX_CHECK(keyboard.leds() == 0);
  keyboard.key(KEY_CAPSLOCK, true);
  keyboard.key(KEY_CAPSLOCK, false);
  KWX_CHECK(keyboard.leds() == InputDevice::CapsLock);

  auto loop = EventLoop::create();
  udev *context = udev_new();
  KWX_CHECK(context);
  int opened = 0;
  auto input =
      Input::create(*loop, context, "kwx-test-no-such-seat",
                    {.open = [&](const char *, int) { return ++opened, -1; },
                     .close = [](int) {}});
  KWX_CHECK(input);
  int added = 0;
  auto onAdded = input->deviceAdded.connect([&](InputDevice &) { ++added; });
  KWX_CHECK(input->start() && input->start());
  loop->dispatch(0);
  input->suspend();
  input->resume();
  KWX_CHECK(added == 0 && opened == 0 && input->devices().empty());
  input.reset();
  udev_unref(context);
}
