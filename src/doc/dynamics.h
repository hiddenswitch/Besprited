// Besprited | Copyright (C) 2026 Veritaware
//
// This file is released under the terms of the MIT license.

#pragma once

namespace doc
{

enum class DynamicSensor
{
  Static = 0,
  Pressure = 1,
  Velocity = 2,
};

struct DynamicsOptions
{
  DynamicSensor size = DynamicSensor::Static;
  DynamicSensor angle = DynamicSensor::Static;
  DynamicSensor gradient = DynamicSensor::Static;

  int minSize = 1;
  int maxSize = 16;
  int minAngle = -180;
  int maxAngle = 180;

  double minPressure = 0.0;
  double maxPressure = 1.0;
  double minVelocity = 0.0;
  double maxVelocity = 100.0;
};

struct DynamicsState
{
  int size = 1;
  int angle = 0;
  double gradient = 0.0;
};

} // namespace doc
