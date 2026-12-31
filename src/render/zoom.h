// Render Library
// Aseprite  | Copyright (C) 2001-2015 David Capello
// Besprited | Copyright (C) 2026      Veritaware
//
// This file is released under the terms of the MIT license.
// Read LICENSE.txt for more information.

#pragma once

#include "gfx/rect.h"

#include <cstdint>
#include <type_traits>

namespace render
{

class Zoom
{
public:
  Zoom(int num, int den);

  [[nodiscard]] int numerator() const { return m_num; }
  [[nodiscard]] int denominator() const { return m_den; }
  [[nodiscard]] bool isFractional() const { return m_num > 1 && m_den > 1; }
  [[nodiscard]] double scale() const { return static_cast<double>(m_num) / static_cast<double>(m_den); }

  // This value isn't used in operator==() or operator!=()
  [[nodiscard]] double internalScale() const { return m_internalScale; }

  template <typename T> [[nodiscard]] T apply(T x) const
  {
    if constexpr (std::is_integral_v<T>)
    {
      const std::int64_t num = static_cast<std::int64_t>(x) * static_cast<std::int64_t>(m_num);
      const std::int64_t den = static_cast<std::int64_t>(m_den);
      if (num >= 0)
        return static_cast<T>(num / den);
      return static_cast<T>(-((-num + den - 1) / den));
    }
    else
    {
      return static_cast<T>(x * static_cast<T>(m_num) / static_cast<T>(m_den));
    }
  }

  template <typename T> [[nodiscard]] T remove(T x) const
  {
    if constexpr (std::is_integral_v<T>)
    {
      const std::int64_t num = static_cast<std::int64_t>(x) * static_cast<std::int64_t>(m_den);
      const std::int64_t den = static_cast<std::int64_t>(m_num);
      if (num >= 0)
        return static_cast<T>(num / den);
      return static_cast<T>(-((-num + den - 1) / den));
    }
    else
    {
      return static_cast<T>(x * static_cast<T>(m_den) / static_cast<T>(m_num));
    }
  }

  [[nodiscard]] gfx::Rect apply(const gfx::Rect& r) const
  {
    return {apply(r.x), apply(r.y), apply(r.x + r.w) - apply(r.x), apply(r.y + r.h) - apply(r.y)};
  }
  [[nodiscard]] gfx::Rect remove(const gfx::Rect& r) const
  {
    return {remove(r.x), remove(r.y), remove(r.x + r.w) - remove(r.x), remove(r.y + r.h) - remove(r.y)};
  }

  void in();
  void out();

  // Returns an linear zoom scale. This position can be incremented
  // or decremented to get a new zoom value.
  [[nodiscard]] int linearScale() const;

  bool operator==(const Zoom& other) const { return m_num == other.m_num && m_den == other.m_den; }

  bool operator!=(const Zoom& other) const { return !operator==(other); }

  static Zoom fromScale(double scale);
  static Zoom fromFractionalScale(double scale);
  static Zoom snapToInteger(double scale);
  static Zoom fromLinearScale(int i);
  static int linearValues();

private:
  static int findClosestLinearScale(double scale);

  int m_num;
  int m_den;

  // Internal scale value used for precise zooming purposes.
  double m_internalScale;
};

} // namespace render
