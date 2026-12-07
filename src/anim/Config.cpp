#include "krakenwx/anim/Config.hpp"

namespace kwx::anim {

bool Config::enabled() const {
  for (const Config *config = this; config; config = config->parent_.get())
    if (config->enabled_)
      return *config->enabled_;
  return true;
}

Style Config::style() const {
  for (const Config *config = this; config; config = config->parent_.get())
    if (config->style_)
      return *config->style_;
  return Spring{};
}

double Config::slowdown() const {
  for (const Config *config = this; config; config = config->parent_.get())
    if (config->slowdown_)
      return *config->slowdown_;
  return 1.0;
}

} // namespace kwx::anim
