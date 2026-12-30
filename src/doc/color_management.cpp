// Besprited | Copyright (C) 2026 Veritaware
//
// This file is released under the terms of the MIT license.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "doc/color_management.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace doc
{
namespace
{

inline uint16_t readBe16(const uint8_t* p)
{
  return (uint16_t(p[0]) << 8) | uint16_t(p[1]);
}

inline uint32_t readBe32(const uint8_t* p)
{
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

inline double readS15Fixed16(const uint8_t* p)
{
  const int32_t v = static_cast<int32_t>(readBe32(p));
  return double(v) / 65536.0;
}

inline void writeBe16(std::vector<uint8_t>& out, uint16_t v)
{
  out.push_back(uint8_t((v >> 8) & 0xff));
  out.push_back(uint8_t(v & 0xff));
}

inline void writeBe32(std::vector<uint8_t>& out, uint32_t v)
{
  out.push_back(uint8_t((v >> 24) & 0xff));
  out.push_back(uint8_t((v >> 16) & 0xff));
  out.push_back(uint8_t((v >> 8) & 0xff));
  out.push_back(uint8_t(v & 0xff));
}

inline void writeS15Fixed16(std::vector<uint8_t>& out, double v)
{
  const int32_t fixed = static_cast<int32_t>(std::llround(v * 65536.0));
  writeBe32(out, static_cast<uint32_t>(fixed));
}

constexpr uint32_t fourcc(char a, char b, char c, char d)
{
  return (uint32_t(uint8_t(a)) << 24) | (uint32_t(uint8_t(b)) << 16) | (uint32_t(uint8_t(c)) << 8) |
         uint32_t(uint8_t(d));
}

std::array<double, 9> matMul3(const std::array<double, 9>& A, const std::array<double, 9>& B)
{
  std::array<double, 9> C{};
  for (int r = 0; r < 3; ++r)
    for (int c = 0; c < 3; ++c)
      C[r * 3 + c] = A[r * 3 + 0] * B[0 * 3 + c] + A[r * 3 + 1] * B[1 * 3 + c] + A[r * 3 + 2] * B[2 * 3 + c];
  return C;
}

bool parseTrcLut(const uint8_t* data, size_t size, std::array<double, 256>& lut)
{
  if (size < 12)
    return false;
  const uint32_t sig = readBe32(data);
  if (sig == fourcc('c', 'u', 'r', 'v'))
  {
    const uint32_t count = readBe32(data + 8);
    if (count == 0)
    {
      for (int i = 0; i < 256; ++i)
        lut[i] = double(i) / 255.0;
      return true;
    }
    if (count == 1)
    {
      if (size < 14)
        return false;
      const double gamma = double(readBe16(data + 12)) / 256.0;
      for (int i = 0; i < 256; ++i)
        lut[i] = std::pow(double(i) / 255.0, gamma);
      return true;
    }
    if (size < 12 + size_t(count) * 2)
      return false;
    for (int i = 0; i < 256; ++i)
    {
      const double pos = (double(i) / 255.0) * double(count - 1);
      const size_t lo = static_cast<size_t>(std::floor(pos));
      const size_t hi = std::min(lo + 1, size_t(count - 1));
      const double frac = pos - double(lo);
      const double v0 = double(readBe16(data + 12 + lo * 2)) / 65535.0;
      const double v1 = double(readBe16(data + 12 + hi * 2)) / 65535.0;
      lut[i] = v0 + (v1 - v0) * frac;
    }
    return true;
  }
  if (sig == fourcc('p', 'a', 'r', 'a'))
  {
    if (size < 16)
      return false;
    const uint16_t funcType = readBe16(data + 8);
    static constexpr size_t kParamCounts[5] = {1, 3, 4, 5, 7};
    if (funcType > 4 || size < 12 + kParamCounts[funcType] * 4)
      return false;
    double p[7] = {0, 0, 0, 0, 0, 0, 0};
    for (size_t k = 0; k < kParamCounts[funcType]; ++k)
      p[k] = readS15Fixed16(data + 12 + k * 4);
    for (int i = 0; i < 256; ++i)
    {
      const double x = double(i) / 255.0;
      double y = x;
      switch (funcType)
      {
      case 0:
        y = std::pow(x, p[0]);
        break;
      case 1:
        y = (x >= -p[2] / p[1]) ? std::pow(p[1] * x + p[2], p[0]) : 0.0;
        break;
      case 2:
        y = (x >= -p[2] / p[1]) ? (std::pow(p[1] * x + p[2], p[0]) + p[3]) : p[3];
        break;
      case 3:
        y = (x >= p[4]) ? std::pow(p[1] * x + p[2], p[0]) : (p[3] * x);
        break;
      case 4:
        y = (x >= p[4]) ? (std::pow(p[1] * x + p[2], p[0]) + p[5]) : (p[3] * x + p[6]);
        break;
      }
      lut[i] = std::clamp(y, 0.0, 1.0);
    }
    return true;
  }
  return false;
}

bool parseXyzTag(const uint8_t* data, size_t size, std::array<double, 3>& xyz)
{
  if (size < 20 || readBe32(data) != fourcc('X', 'Y', 'Z', ' '))
    return false;
  xyz[0] = readS15Fixed16(data + 8);
  xyz[1] = readS15Fixed16(data + 12);
  xyz[2] = readS15Fixed16(data + 16);
  return true;
}

} // namespace

ColorTransform ColorTransform::createToSRGB(const ColorSpace& src)
{
  ColorTransform xform;
  if (src.type() == ColorSpace::None)
    return xform;

  if (src.type() == ColorSpace::SRGB)
  {
    if (!src.hasGamma() || std::abs(src.gamma() - 2.2) < 1e-3)
      return xform;
    xform.m_identity = false;
    for (int i = 0; i < 256; ++i)
    {
      const double v = std::pow(double(i) / 255.0, src.gamma());
      xform.m_rLut[i] = xform.m_gLut[i] = xform.m_bLut[i] = v;
    }
    return xform;
  }

  // Parse ICC v2/v4 RGB Matrix-TRC tags
  const auto& icc = src.iccData();
  if (icc.size() < 132)
    return xform;

  const uint32_t tagCount = readBe32(icc.data() + 128);
  if (tagCount > 1024 || 132u + size_t(tagCount) * 12u > icc.size())
    return xform;

  std::array<double, 3> rXYZ{}, gXYZ{}, bXYZ{};
  bool hasRXYZ = false, hasGXYZ = false, hasBXYZ = false;
  bool hasRTRC = false, hasGTRC = false, hasBTRC = false;

  for (uint32_t i = 0; i < tagCount; ++i)
  {
    const uint8_t* entry = icc.data() + 132 + size_t(i) * 12;
    const uint32_t sig = readBe32(entry);
    const uint32_t off = readBe32(entry + 4);
    const uint32_t len = readBe32(entry + 8);
    if (size_t(off) + size_t(len) > icc.size())
      continue;
    const uint8_t* tagData = icc.data() + off;
    if (sig == fourcc('r', 'X', 'Y', 'Z'))
      hasRXYZ = parseXyzTag(tagData, len, rXYZ);
    else if (sig == fourcc('g', 'X', 'Y', 'Z'))
      hasGXYZ = parseXyzTag(tagData, len, gXYZ);
    else if (sig == fourcc('b', 'X', 'Y', 'Z'))
      hasBXYZ = parseXyzTag(tagData, len, bXYZ);
    else if (sig == fourcc('r', 'T', 'R', 'C'))
      hasRTRC = parseTrcLut(tagData, len, xform.m_rLut);
    else if (sig == fourcc('g', 'T', 'R', 'C'))
      hasGTRC = parseTrcLut(tagData, len, xform.m_gLut);
    else if (sig == fourcc('b', 'T', 'R', 'C'))
      hasBTRC = parseTrcLut(tagData, len, xform.m_bLut);
  }

  if (!hasRXYZ || !hasGXYZ || !hasBXYZ || !hasRTRC || !hasGTRC || !hasBTRC)
    return xform;

  // ICC rXYZ/gXYZ/bXYZ columns are already chromatically adapted to PCS D50.
  const std::array<double, 9> rgbToXyzD50 = {
      rXYZ[0], gXYZ[0], bXYZ[0],
      rXYZ[1], gXYZ[1], bXYZ[1],
      rXYZ[2], gXYZ[2], bXYZ[2],
  };

  // Standard Bradford D50 -> D65 chromatic adaptation matrix
  static constexpr std::array<double, 9> kBradfordD50ToD65 = {
       0.9555766, -0.0230393,  0.0631636,
      -0.0282895,  1.0099416,  0.0210077,
       0.0122982, -0.0204830,  1.3299098,
  };

  // Standard IEC 61966-2-1 XYZ (D65) -> linear sRGB matrix
  static constexpr std::array<double, 9> kXyzD65ToLinearSrgb = {
       3.2406255, -1.5372080, -0.4986286,
      -0.9689307,  1.8757561,  0.0415175,
       0.0557101, -0.2040211,  1.0569959,
  };

  const auto xyzD50ToSrgb = matMul3(kXyzD65ToLinearSrgb, kBradfordD50ToD65);
  xform.m_matrix = matMul3(xyzD50ToSrgb, rgbToXyzD50);
  xform.m_identity = false;
  return xform;
}

color_t ColorTransform::convertRgba(color_t c) const
{
  if (m_identity)
    return c;
  const int a = rgba_geta(c);
  if (a == 0)
    return c;

  const double lr = m_rLut[rgba_getr(c)];
  const double lg = m_gLut[rgba_getg(c)];
  const double lb = m_bLut[rgba_getb(c)];

  const double sr = m_matrix[0] * lr + m_matrix[1] * lg + m_matrix[2] * lb;
  const double sg = m_matrix[3] * lr + m_matrix[4] * lg + m_matrix[5] * lb;
  const double sb = m_matrix[6] * lr + m_matrix[7] * lg + m_matrix[8] * lb;

  const int outR = std::clamp(static_cast<int>(std::lround(linearToSrgb(sr) * 255.0)), 0, 255);
  const int outG = std::clamp(static_cast<int>(std::lround(linearToSrgb(sg) * 255.0)), 0, 255);
  const int outB = std::clamp(static_cast<int>(std::lround(linearToSrgb(sb) * 255.0)), 0, 255);
  return rgba(outR, outG, outB, a);
}

void ColorTransform::convertImage(Image* image) const
{
  if (m_identity || !image || image->pixelFormat() != IMAGE_RGB)
    return;
  const int w = image->width();
  const int h = image->height();
  for (int y = 0; y < h; ++y)
  {
    auto* row = reinterpret_cast<uint32_t*>(image->getPixelAddress(0, y));
    for (int x = 0; x < w; ++x)
      row[x] = convertRgba(row[x]);
  }
}

std::vector<uint8_t> buildMatrixIccProfile(const std::array<double, 3>& rXYZ,
                                           const std::array<double, 3>& gXYZ,
                                           const std::array<double, 3>& bXYZ,
                                           double gamma)
{
  std::vector<uint8_t> out(128, 0);
  // Minimal ICC v2.1 header
  out[8] = 2; // major version 2
  out[9] = 0x10;
  std::memcpy(out.data() + 12, "mntrRGB XYZ ", 12);
  std::memcpy(out.data() + 36, "acsp", 4);

  // 6 tags: rXYZ, gXYZ, bXYZ, rTRC, gTRC, bTRC (shared TRC payload)
  constexpr uint32_t kTagCount = 6;
  writeBe32(out, kTagCount);

  const uint32_t tableEnd = 132 + kTagCount * 12;
  const uint32_t rXyzOff = tableEnd;
  const uint32_t gXyzOff = rXyzOff + 20;
  const uint32_t bXyzOff = gXyzOff + 20;
  const uint32_t trcOff = bXyzOff + 20;
  const uint32_t trcLen = 14;

  auto pushTagEntry = [&](uint32_t sig, uint32_t off, uint32_t len)
  {
    writeBe32(out, sig);
    writeBe32(out, off);
    writeBe32(out, len);
  };
  pushTagEntry(fourcc('r', 'X', 'Y', 'Z'), rXyzOff, 20);
  pushTagEntry(fourcc('g', 'X', 'Y', 'Z'), gXyzOff, 20);
  pushTagEntry(fourcc('b', 'X', 'Y', 'Z'), bXyzOff, 20);
  pushTagEntry(fourcc('r', 'T', 'R', 'C'), trcOff, trcLen);
  pushTagEntry(fourcc('g', 'T', 'R', 'C'), trcOff, trcLen);
  pushTagEntry(fourcc('b', 'T', 'R', 'C'), trcOff, trcLen);

  auto pushXyzPayload = [&](const std::array<double, 3>& xyz)
  {
    writeBe32(out, fourcc('X', 'Y', 'Z', ' '));
    writeBe32(out, 0);
    writeS15Fixed16(out, xyz[0]);
    writeS15Fixed16(out, xyz[1]);
    writeS15Fixed16(out, xyz[2]);
  };
  pushXyzPayload(rXYZ);
  pushXyzPayload(gXYZ);
  pushXyzPayload(bXYZ);

  writeBe32(out, fourcc('c', 'u', 'r', 'v'));
  writeBe32(out, 0);
  writeBe32(out, 1); // single 8.8 gamma
  writeBe16(out, static_cast<uint16_t>(std::clamp(std::lround(gamma * 256.0), 1L, 65535L)));
  while (out.size() % 4 != 0)
    out.push_back(0);

  // Patch profile size at bytes 0..3
  const uint32_t totalSize = static_cast<uint32_t>(out.size());
  out[0] = uint8_t((totalSize >> 24) & 0xff);
  out[1] = uint8_t((totalSize >> 16) & 0xff);
  out[2] = uint8_t((totalSize >> 8) & 0xff);
  out[3] = uint8_t(totalSize & 0xff);
  return out;
}

} // namespace doc
