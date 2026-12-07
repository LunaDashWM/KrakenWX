#include "Check.hpp"

#include "krakenwx/core/EventLoop.hpp"
#include "krakenwx/x11/connection/Connection.hpp"

using namespace kwx;

int main() {
  auto loop = EventLoop::create();
  KWX_CHECK(loop);
  // No X server runs in the test environment.
  KWX_CHECK(!x11::Connection::create(*loop));
}
