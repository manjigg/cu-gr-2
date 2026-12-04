#pragma once
#include "JdagTypes.h"

namespace native3d {
// Loads the FLUTE lookup tables exactly once before routing starts.
void initializeFlute();
}
