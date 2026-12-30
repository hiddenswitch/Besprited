// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "app/tools/gradient.h"

#include "doc/blend_funcs.h"
#include "doc/image.h"
#include "doc/mask.h"
#include "doc/palette.h"
#include "doc/primitives.h"

#include <algorithm>
#include <cmath>

namespace app::tools
{
namespace
{

static constexpr uint8_t kBayer2x2[4] = {
    0, 2,
    3, 1,
};

static constexpr uint8_t kBayer4x4[16] = {
     0,  8,  2, 10,
    12,  4, 14,  6,
     3, 11,  1,  9,
    15,  7, 13,  5,
};

static constexpr uint8_t kBayer8x8[64] = {
     0, 32,  8, 40,  2, 34, 10, 42,
    48, 16, 56, 24, 50, 18, 58, 26,
    12, 44,  4, 36, 14, 46,  6, 38,
    60, 28, 52, 20, 62, 30, 54, 22,
     3, 35, 11, 43,  1, 33,  9, 41,
    51, 19, 59, 27, 49, 17, 57, 25,
    15, 47,  7, 39, 13, 45,  5, 37,
    63, 31, 55, 23, 61, 29, 53, 21,
};

inline int positiveMod(int v, int m)
{
  const int r = v % m;
  return r < 0 ? r + m : r;
}

} // namespace

double bayerThreshold(int x, int y, DitherMatrix matrix)
{
  switch (matrix)
  {
  case DitherMatrix::Bayer2x2:
  {
    const int bx = positiveMod(x, 2);
    const int by = positiveMod(y, 2);
    return (double(kBayer2x2[by * 2 + bx]) + 0.5) / 4.0;
  }
  case DitherMatrix::Bayer4x4:
  {
    const int bx = positiveMod(x, 4);
    const int by = positiveMod(y, 4);
    return (double(kBayer4x4[by * 4 + bx]) + 0.5) / 16.0;
  }
  case DitherMatrix::Bayer8x8:
  {
    const int bx = positiveMod(x, 8);
    const int by = positiveMod(y, 8);
    return (double(kBayer8x8[by * 8 + bx]) + 0.5) / 64.0;
  }
  case DitherMatrix::None:
  default:
    return 0.5;
  }
}

void renderGradient(doc::Image* dst, const gfx::Rect& clip, const doc::Mask* mask,
                    const doc::Palette* palette, doc::color_t fg, doc::color_t bg,
                    const GradientOptions& opts)
{
  if (!dst)
    return;
  const gfx::Rect area = clip.createIntersection(dst->bounds());
  if (area.isEmpty())
    return;

  const double dx = double(opts.end.x - opts.start.x);
  const double dy = double(opts.end.y - opts.start.y);
  const double lenSq = dx * dx + dy * dy;
  const double radius = std::sqrt(lenSq);
  const int opacity = std::clamp(opts.opacity, 0, 255);
  const bool useMask = mask && !mask->isEmpty();

  for (int y = area.y; y < area.y2(); ++y)
  {
    for (int x = area.x; x < area.x2(); ++x)
    {
      if (useMask && !mask->containsPoint(x, y))
        continue;

      double t = 0.0;
      if (lenSq > 1e-9)
      {
        const double px = double(x - opts.start.x);
        const double py = double(y - opts.start.y);
        if (opts.type == GradientType::Radial)
          t = std::sqrt(px * px + py * py) / radius;
        else
          t = (px * dx + py * dy) / lenSq;
      }
      t = std::clamp(t, 0.0, 1.0);

      doc::color_t out = fg;
      if (opts.dither != DitherMatrix::None)
      {
        const double threshold = bayerThreshold(x, y, opts.dither);
        out = (t >= threshold) ? bg : fg;
      }
      else
      {
        switch (dst->pixelFormat())
        {
        case doc::IMAGE_RGB:
        {
          const int r = static_cast<int>(std::lround(doc::rgba_getr(fg) * (1.0 - t) + doc::rgba_getr(bg) * t));
          const int g = static_cast<int>(std::lround(doc::rgba_getg(fg) * (1.0 - t) + doc::rgba_getg(bg) * t));
          const int b = static_cast<int>(std::lround(doc::rgba_getb(fg) * (1.0 - t) + doc::rgba_getb(bg) * t));
          const int a = static_cast<int>(std::lround(doc::rgba_geta(fg) * (1.0 - t) + doc::rgba_geta(bg) * t));
          out = doc::rgba(r, g, b, a);
          break;
        }
        case doc::IMAGE_GRAYSCALE:
        {
          const int v = static_cast<int>(std::lround(doc::graya_getv(fg) * (1.0 - t) + doc::graya_getv(bg) * t));
          const int a = static_cast<int>(std::lround(doc::graya_geta(fg) * (1.0 - t) + doc::graya_geta(bg) * t));
          out = doc::graya(v, a);
          break;
        }
        case doc::IMAGE_INDEXED:
        {
          if (palette && int(fg) < palette->size() && int(bg) < palette->size())
          {
            const doc::color_t cf = palette->getEntry(int(fg));
            const doc::color_t cb = palette->getEntry(int(bg));
            const int r = static_cast<int>(std::lround(doc::rgba_getr(cf) * (1.0 - t) + doc::rgba_getr(cb) * t));
            const int g = static_cast<int>(std::lround(doc::rgba_getg(cf) * (1.0 - t) + doc::rgba_getg(cb) * t));
            const int b = static_cast<int>(std::lround(doc::rgba_getb(cf) * (1.0 - t) + doc::rgba_getb(cb) * t));
            const int a = static_cast<int>(std::lround(doc::rgba_geta(cf) * (1.0 - t) + doc::rgba_geta(cb) * t));
            out = palette->findBestfit(r, g, b, a, dst->maskColor());
          }
          else
          {
            out = (t >= 0.5) ? bg : fg;
          }
          break;
        }
        default:
          break;
        }
      }

      if (opacity < 255)
      {
        const doc::color_t existing = doc::get_pixel(dst, x, y);
        if (dst->pixelFormat() == doc::IMAGE_RGB)
          out = doc::rgba_blender_normal(existing, out, opacity);
        else if (dst->pixelFormat() == doc::IMAGE_GRAYSCALE)
          out = doc::graya_blender_normal(existing, out, opacity);
      }
      doc::put_pixel(dst, x, y, out);
    }
  }
}

} // namespace app::tools
