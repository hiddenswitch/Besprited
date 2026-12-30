// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#pragma once

#include "doc/dynamics.h"

namespace app::tools
{

// Evaluates tablet pressure [0..1] and pointer velocity (px/sec) through the
// configured DynamicsOptions, returning clamped brush size, angle, and gradient factor.
doc::DynamicsState evaluateDynamics(const doc::DynamicsOptions& opts, double pressure, double velocity);

// Global active brush dynamics options configured via DynamicsPopup / ContextBar.
doc::DynamicsOptions& activeDynamicsOptions();

} // namespace app::tools
