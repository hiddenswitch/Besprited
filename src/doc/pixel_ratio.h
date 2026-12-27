// Besprited | Copyright (C) 2026 Veritaware
//
// This file is released under the terms of the MIT license.

#pragma once

#include <algorithm>

namespace doc
{

struct PixelRatio
{
  int w = 1;
  int h = 1;

  PixelRatio() = default;
  PixelRatio(int width, int height)
    : w(std::max(1, width))
    , h(std::max(1, height))
  {
  }

  bool operator==(const PixelRatio& o) const { return w == o.w && h == o.h; }
  bool operator!=(const PixelRatio& o) const { return !(*this == o); }
};

} // namespace doc
