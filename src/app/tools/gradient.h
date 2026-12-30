// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#pragma once

#include "doc/color.h"
#include "gfx/point.h"
#include "gfx/rect.h"

namespace doc
{
class Image;
class Mask;
class Palette;
} // namespace doc

namespace app::tools
{

enum class GradientType
{
  Linear = 0,
  Radial = 1,
};

enum class DitherMatrix
{
  None = 0,
  Bayer2x2 = 1,
  Bayer4x4 = 2,
  Bayer8x8 = 3,
};

struct GradientOptions
{
  gfx::Point start{0, 0};
  gfx::Point end{0, 0};
  GradientType type = GradientType::Linear;
  DitherMatrix dither = DitherMatrix::Bayer4x4;
  int opacity = 255;
};

// Returns normalized Bayer threshold in [0, 1) for pixel (x, y).
double bayerThreshold(int x, int y, DitherMatrix matrix);

// Renders a linear or radial gradient with optional ordered Bayer dithering
// into `dst` (RGB, Grayscale, or Indexed) clipped to `clip` and optional `mask`.
void renderGradient(doc::Image* dst, const gfx::Rect& clip, const doc::Mask* mask,
                    const doc::Palette* palette, doc::color_t fg, doc::color_t bg,
                    const GradientOptions& opts);

} // namespace app::tools
