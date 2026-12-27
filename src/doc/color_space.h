// Besprited | Copyright (C) 2026 Veritaware
//
// This file is released under the terms of the MIT license.

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace doc
{

inline double srgbToLinear(double s)
{
  s = std::clamp(s, 0.0, 1.0);
  if (s <= 0.04045)
    return s / 12.92;
  return std::pow((s + 0.055) / 1.055, 2.4);
}

inline double linearToSrgb(double l)
{
  l = std::clamp(l, 0.0, 1.0);
  if (l <= 0.0031308)
    return l * 12.92;
  return 1.055 * std::pow(l, 1.0 / 2.4) - 0.055;
}

class ColorSpace
{
public:
  enum Type : uint16_t
  {
    None = 0,
    SRGB = 1,
    ICC = 2,
  };

  ColorSpace() = default;

  static ColorSpace MakeNone() { return ColorSpace(); }

  static ColorSpace MakeSRGB(double gamma = 0.0)
  {
    ColorSpace cs;
    cs.m_type = SRGB;
    if (gamma > 0.0)
    {
      cs.m_hasGamma = true;
      cs.m_gamma = gamma;
    }
    return cs;
  }

  static ColorSpace MakeICC(std::vector<uint8_t> iccBytes, double gamma = 0.0)
  {
    ColorSpace cs;
    cs.m_type = ICC;
    cs.m_iccData = std::move(iccBytes);
    if (gamma > 0.0)
    {
      cs.m_hasGamma = true;
      cs.m_gamma = gamma;
    }
    return cs;
  }

  Type type() const { return m_type; }
  bool hasGamma() const { return m_hasGamma; }
  double gamma() const { return m_gamma; }
  const std::vector<uint8_t>& iccData() const { return m_iccData; }

  bool operator==(const ColorSpace& o) const
  {
    return m_type == o.m_type && m_hasGamma == o.m_hasGamma &&
           (!m_hasGamma || std::abs(m_gamma - o.m_gamma) < 1e-4) && m_iccData == o.m_iccData;
  }
  bool operator!=(const ColorSpace& o) const { return !(*this == o); }

  // Serialize to Aseprite 0x2007 chunk payload bytes.
  std::vector<uint8_t> encodeAseChunk() const
  {
    std::vector<uint8_t> out;
    if (m_type == None)
      return out;
    auto push16 = [&](uint16_t v)
    {
      out.push_back(uint8_t(v & 0xff));
      out.push_back(uint8_t((v >> 8) & 0xff));
    };
    auto push32 = [&](uint32_t v)
    {
      out.push_back(uint8_t(v & 0xff));
      out.push_back(uint8_t((v >> 8) & 0xff));
      out.push_back(uint8_t((v >> 16) & 0xff));
      out.push_back(uint8_t((v >> 24) & 0xff));
    };
    push16(static_cast<uint16_t>(m_type));
    push16(m_hasGamma ? 1u : 0u);
    const uint32_t fixedGamma = m_hasGamma ? static_cast<uint32_t>(std::lround(m_gamma * 65536.0)) : 0u;
    push32(fixedGamma);
    for (int i = 0; i < 8; ++i)
      out.push_back(0);
    if (m_type == ICC)
    {
      push32(static_cast<uint32_t>(m_iccData.size()));
      out.insert(out.end(), m_iccData.begin(), m_iccData.end());
    }
    return out;
  }

  static ColorSpace decodeAseChunk(const std::vector<uint8_t>& data)
  {
    if (data.size() < 16)
      return MakeNone();
    auto read16 = [&](size_t off) -> uint16_t
    { return uint16_t(data[off]) | (uint16_t(data[off + 1]) << 8); };
    auto read32 = [&](size_t off) -> uint32_t
    {
      return uint32_t(data[off]) | (uint32_t(data[off + 1]) << 8) | (uint32_t(data[off + 2]) << 16) |
             (uint32_t(data[off + 3]) << 24);
    };
    const uint16_t type = read16(0);
    const uint16_t flags = read16(2);
    const uint32_t fixedGamma = read32(4);
    const double gamma = (flags & 1u) ? (double(fixedGamma) / 65536.0) : 0.0;
    if (type == SRGB)
      return MakeSRGB(gamma);
    if (type == ICC && data.size() >= 20)
    {
      const uint32_t iccLen = read32(16);
      if (20u + iccLen <= data.size())
      {
        std::vector<uint8_t> icc(data.begin() + 20, data.begin() + 20 + iccLen);
        return MakeICC(std::move(icc), gamma);
      }
    }
    return MakeNone();
  }

private:
  Type m_type = None;
  bool m_hasGamma = false;
  double m_gamma = 0.0;
  std::vector<uint8_t> m_iccData;
};

} // namespace doc
