// Besprited | Copyright (C) 2026 Veritaware
//
// This file is released under the terms of the MIT license.

#pragma once

#include "doc/color.h"
#include "doc/color_space.h"
#include "doc/image.h"

#include <array>
#include <cstdint>
#include <vector>

namespace doc
{

// Parsed RGB Matrix-TRC ICC profile (v2 / v4) mapped to D65 sRGB.
// Supports rXYZ/gXYZ/bXYZ, rTRC/gTRC/bTRC ('curv' & 'para' types 0-4),
// wtpt chromatic adaptation (Bradford D50 -> D65), and fast 256-entry LUTs.
class ColorTransform
{
public:
  ColorTransform() = default;

  static ColorTransform createToSRGB(const ColorSpace& src);

  bool isIdentity() const { return m_identity; }

  color_t convertRgba(color_t c) const;
  void convertImage(Image* image) const;

  const std::array<double, 9>& matrix() const { return m_matrix; }

private:
  bool m_identity = true;
  std::array<double, 256> m_rLut{};
  std::array<double, 256> m_gLut{};
  std::array<double, 256> m_bLut{};
  // 3x3 linear RGB -> linear sRGB matrix (row-major)
  std::array<double, 9> m_matrix{1, 0, 0, 0, 1, 0, 0, 0, 1};
};

// Synthesizes a valid minimal RGB Matrix-TRC ICC v2 profile with the given
// PCS D50 XYZ primary columns and power gamma (useful for color-profile
// round-tripping and testing Display P3, Adobe RGB, ProPhoto, etc.).
std::vector<uint8_t> buildMatrixIccProfile(const std::array<double, 3>& rXYZ,
                                           const std::array<double, 3>& gXYZ,
                                           const std::array<double, 3>& bXYZ,
                                           double gamma);

} // namespace doc
