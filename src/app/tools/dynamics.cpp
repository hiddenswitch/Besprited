// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "app/tools/dynamics.h"

#include <algorithm>
#include <cmath>

namespace app::tools
{
namespace
{
double normalize(double v, double lo, double hi)
{
  if (hi <= lo)
    return 0.0;
  return std::clamp((v - lo) / (hi - lo), 0.0, 1.0);
}

double sensorValue(doc::DynamicSensor sensor, const doc::DynamicsOptions& opts, double pressure, double velocity)
{
  switch (sensor)
  {
  case doc::DynamicSensor::Pressure:
    return normalize(pressure, opts.minPressure, opts.maxPressure);
  case doc::DynamicSensor::Velocity:
    return normalize(velocity, opts.minVelocity, opts.maxVelocity);
  case doc::DynamicSensor::Static:
  default:
    return 1.0;
  }
}
} // namespace

doc::DynamicsState evaluateDynamics(const doc::DynamicsOptions& opts, double pressure, double velocity)
{
  doc::DynamicsState out;
  if (opts.size == doc::DynamicSensor::Static)
  {
    out.size = std::max(1, opts.maxSize);
  }
  else
  {
    const double t = sensorValue(opts.size, opts, pressure, velocity);
    out.size = std::max(1, static_cast<int>(std::lround(opts.minSize + t * (opts.maxSize - opts.minSize))));
  }

  if (opts.angle == doc::DynamicSensor::Static)
  {
    out.angle = 0;
  }
  else
  {
    const double t = sensorValue(opts.angle, opts, pressure, velocity);
    out.angle = static_cast<int>(std::lround(opts.minAngle + t * (opts.maxAngle - opts.minAngle)));
  }

  if (opts.gradient == doc::DynamicSensor::Static)
  {
    out.gradient = 0.0;
  }
  else
  {
    out.gradient = sensorValue(opts.gradient, opts, pressure, velocity);
  }
  return out;
}

} // namespace app::tools
