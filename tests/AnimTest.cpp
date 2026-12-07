#include "Check.hpp"

#include "krakenwx/anim/Animated.hpp"

#include <cmath>
#include <memory>

using namespace kwx::anim;
using namespace std::chrono_literals;

namespace {

void springs() {
  for (const double damping : {0.5, 1.0, 2.0}) {
    Spring spring{.stiffness = 400.0, .dampingRatio = damping};
    double offset = 100.0, velocity = 0.0;
    for (int frame = 0; frame < 600 && !spring.settled(offset, velocity);
         ++frame)
      spring.step(offset, velocity, 1.0 / 144.0);
    KWX_CHECK(spring.settled(offset, velocity));

    // One long step lands where many short ones do.
    double a = 100.0, va = 0.0, b = 100.0, vb = 0.0;
    spring.step(a, va, 0.1);
    for (int i = 0; i < 10; ++i)
      spring.step(b, vb, 0.01);
    KWX_CHECK(std::abs(a - b) < 1e-9 && std::abs(va - vb) < 1e-9);
  }
}

void curves() {
  const Curve linear = Curve::bezier(0, 0, 1, 1);
  for (float t : {0.0f, 0.25f, 0.5f, 1.0f})
    KWX_CHECK(std::abs(linear(t) - t) < 1e-3f);
  const Curve easeOut = Curve::bezier(0, 0, 0.58f, 1);
  KWX_CHECK(easeOut(0.5f) > 0.6f && easeOut(1) == 1 && easeOut(0) == 0);
  const Curve overshoot = Curve::bezier(0.34f, 1.56f, 0.64f, 1);
  KWX_CHECK(overshoot(0.7f) > 1);
  KWX_CHECK(Curve::steps(4)(0.3f) == 0.25f && Curve::steps(4)(1) == 1);
  KWX_CHECK(Curve::linear()(0.3f) == 0.3f);
}

void configs() {
  auto all = std::make_shared<Config>();
  all->setStyle(Timed{Curve::linear(), 100ms});
  auto windows = std::make_shared<Config>(all);
  KWX_CHECK(std::holds_alternative<Timed>(windows->style()));
  windows->setStyle(Spring{});
  KWX_CHECK(std::holds_alternative<Spring>(windows->style()));
  all->setEnabled(false);
  KWX_CHECK(!windows->enabled());
  windows->setEnabled(true);
  KWX_CHECK(windows->enabled() && !all->enabled());
}

void animations() {
  Animator animator;
  int started = 0;
  auto onStart = animator.started.connect([&] { ++started; });
  auto timed = std::make_shared<Config>();
  timed->setStyle(Timed{Curve::linear(), 100ms});

  float applied = -1;
  Animated<float> fade(animator, timed, 0, [&](float v) { applied = v; });
  const Time base = animator.now();
  fade.setTarget(100);
  KWX_CHECK(animator.running() && started == 1);
  animator.tick(base + 50ms);
  KWX_CHECK(std::abs(applied - 50) < 5);
  animator.tick(base + 40ms); // the past is ignored
  KWX_CHECK(std::abs(fade.value() - 50) < 5);
  int finished = 0;
  auto onFinish = fade.finished.connect([&] { ++finished; });
  animator.tick(base + 200ms);
  KWX_CHECK(fade.value() == 100 && applied == 100 && finished == 1);
  KWX_CHECK(!animator.running());

  // A spring keeps its velocity when retargeted.
  auto springy = std::make_shared<Config>();
  springy->setStyle(Spring{.stiffness = 200});
  Animated<std::array<float, 2>> move(animator, springy, {0, 0});
  Time time = animator.now();
  move.setTarget({100, 0});
  time += 30ms;
  animator.tick(time);
  const float before = move.value()[0];
  KWX_CHECK(before > 0 && before < 100);
  move.setTarget({0, 0});
  time += 5ms;
  animator.tick(time);
  KWX_CHECK(move.value()[0] > before);
  KWX_CHECK(move.progress() < 1);
  for (int i = 0; i < 1000 && move.running(); ++i)
    animator.tick(time += 7ms);
  KWX_CHECK(!move.running() && move.value()[0] == 0);

  // Disabled configs jump.
  auto off = std::make_shared<Config>(springy);
  off->setEnabled(false);
  Animated<float> instant(animator, off, 0);
  instant.setTarget(5);
  KWX_CHECK(!instant.running() && instant.value() == 5);

  // Timers sequence animations; destroying one cancels it.
  int fired = 0;
  Timer timer(animator, 20ms, [&] { ++fired; });
  {
    Timer cancelled(animator, 10ms, [&] { fired += 10; });
  }
  time = animator.now();
  animator.tick(time + 10ms);
  KWX_CHECK(fired == 0);
  animator.tick(time + 30ms);
  KWX_CHECK(fired == 1 && !animator.running());

  // An animation may destroy itself when it finishes.
  auto doomed = std::make_unique<Animated<float>>(animator, timed, 0);
  auto destroy = doomed->finished.connect([&] { doomed.reset(); });
  doomed->setTarget(1);
  animator.tick(animator.now() + 1s);
  KWX_CHECK(!doomed && !animator.running());
}

} // namespace

int main() {
  springs();
  curves();
  configs();
  animations();
}
