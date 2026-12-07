#include "krakenwx/core/UniqueFd.hpp"

#include <fcntl.h>

namespace kwx {

UniqueFd UniqueFd::duplicate() const {
  return UniqueFd(fd_ >= 0 ? fcntl(fd_, F_DUPFD_CLOEXEC, 0) : -1);
}

} // namespace kwx
