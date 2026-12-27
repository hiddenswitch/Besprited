// Besprited | Copyright (C) 2026 Veritaware
//
// This file is released under the terms of the MIT license.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "doc/algorithm/skew_image.h"

#include "doc/image.h"
#include "doc/primitives.h"

#include <algorithm>
#include <cmath>

namespace doc::algorithm
{
namespace
{
constexpr double kPi = 3.14159265358979323846;

double clampedTan(double deg)
{
  const double clamped = std::clamp(deg, -80.0, 80.0);
  return std::tan(clamped * kPi / 180.0);
}
} // namespace

ImageRef skew_image(const Image* src, double skewXDeg, double skewYDeg)
{
  if (!src || src->width() <= 0 || src->height() <= 0)
    return nullptr;

  const double sx = clampedTan(skewXDeg);
  const double sy = clampedTan(skewYDeg);
  const int sw = src->width();
  const int sh = src->height();

  // Compute exact destination bounding box over all 4 corners.
  int minX = 0, maxX = 0, minY = 0, maxY = 0;
  bool first = true;
  for (int cy : {0, sh - 1})
  {
    for (int cx : {0, sw - 1})
    {
      const int dx = cx + static_cast<int>(std::lround(cy * sx));
      const int dy = cy + static_cast<int>(std::lround(dx * sy));
      if (first)
      {
        minX = maxX = dx;
        minY = maxY = dy;
        first = false;
      }
      else
      {
        minX = std::min(minX, dx);
        maxX = std::max(maxX, dx);
        minY = std::min(minY, dy);
        maxY = std::max(maxY, dy);
      }
    }
  }

  const int dw = std::max(1, maxX - minX + 1);
  const int dh = std::max(1, maxY - minY + 1);
  ImageRef dst(Image::create(src->pixelFormat(), dw, dh));
  dst->setMaskColor(src->maskColor());
  clear_image(dst.get(), src->maskColor());

  // Inverse mapping (nearest neighbor, pixel-art crisp) prevents holes!
  for (int y = 0; y < dh; ++y)
  {
    const int worldY = y + minY;
    for (int x = 0; x < dw; ++x)
    {
      const int worldX = x + minX;
      const int origY = worldY - static_cast<int>(std::lround(worldX * sy));
      const int origX = worldX - static_cast<int>(std::lround(origY * sx));
      if (origX >= 0 && origX < sw && origY >= 0 && origY < sh)
        put_pixel(dst.get(), x, y, get_pixel(src, origX, origY));
    }
  }
  return dst;
}

} // namespace doc::algorithm
