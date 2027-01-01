#include "GpuMaze.h"
#include "JdagTypes.h"

namespace native3d {
bool gpuDeadlineExpired(const Deadline* deadline) {
    return deadline && deadline->expired();
}
} // namespace native3d
