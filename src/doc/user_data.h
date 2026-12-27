// Document Library
// Aseprite  | Copyright (C) 2001-2015 David Capello
// Besprited | Copyright (C) 2026      Veritaware
//
// This file is released under the terms of the MIT license.
// Read LICENSE.txt for more information.

#pragma once

#include "doc/color.h"
#include "gfx/point.h"
#include "gfx/rect.h"
#include "gfx/size.h"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace doc
{

// 16.16 signed fixed-point value (Aseprite property type 0x000A)
struct FixedProperty
{
  int32_t value = 0;
  bool operator==(const FixedProperty& other) const = default;
};

using UuidBytes = std::array<uint8_t, 16>;

struct PropertyValue;
using PropertiesList = std::vector<PropertyValue>;
using PropertiesMap = std::map<std::string, PropertyValue>;
using PropertiesMaps = std::map<std::string, PropertiesMap>;

// Typed Aseprite 1.3 UserData property value covering all 19 official binary types.
struct PropertyValue
{
  using Variant = std::variant<std::monostate, bool, int8_t, uint8_t, int16_t, uint16_t, int32_t, uint32_t, int64_t,
                               uint64_t, FixedProperty, float, double, std::string, gfx::Point, gfx::Size, gfx::Rect,
                               PropertiesList, PropertiesMap, UuidBytes>;

  Variant data;

  PropertyValue() = default;
  explicit PropertyValue(Variant v)
    : data(std::move(v))
  {
  }

  static PropertyValue fromBool(bool v) { return PropertyValue(v); }
  static PropertyValue fromInt8(int8_t v) { return PropertyValue(v); }
  static PropertyValue fromUint8(uint8_t v) { return PropertyValue(v); }
  static PropertyValue fromInt16(int16_t v) { return PropertyValue(v); }
  static PropertyValue fromUint16(uint16_t v) { return PropertyValue(v); }
  static PropertyValue fromInt32(int32_t v) { return PropertyValue(v); }
  static PropertyValue fromUint32(uint32_t v) { return PropertyValue(v); }
  static PropertyValue fromInt64(int64_t v) { return PropertyValue(v); }
  static PropertyValue fromUint64(uint64_t v) { return PropertyValue(v); }
  static PropertyValue fromFixed(int32_t v) { return PropertyValue(FixedProperty{v}); }
  static PropertyValue fromFloat(float v) { return PropertyValue(v); }
  static PropertyValue fromDouble(double v) { return PropertyValue(v); }
  static PropertyValue fromString(std::string v) { return PropertyValue(std::move(v)); }
  static PropertyValue fromPoint(gfx::Point v) { return PropertyValue(v); }
  static PropertyValue fromSize(gfx::Size v) { return PropertyValue(v); }
  static PropertyValue fromRect(gfx::Rect v) { return PropertyValue(v); }
  static PropertyValue fromVector(PropertiesList v) { return PropertyValue(std::move(v)); }
  static PropertyValue fromMap(PropertiesMap v) { return PropertyValue(std::move(v)); }
  static PropertyValue fromUuid(UuidBytes v) { return PropertyValue(v); }

  bool operator==(const PropertyValue& other) const = default;
};

class UserData
{
public:
  UserData()
    : m_color(0)
  {
  }

  size_t size() const { return m_text.size(); }
  bool isEmpty() const { return m_text.empty() && !doc::rgba_geta(m_color) && m_propertiesMaps.empty(); }

  const std::string& text() const { return m_text; }
  color_t color() const { return m_color; }

  void setText(const std::string& text) { m_text = text; }
  void setColor(color_t color) { m_color = color; }

  PropertiesMap& properties(const std::string& extensionKey = std::string()) { return m_propertiesMaps[extensionKey]; }
  const PropertiesMaps& propertiesMaps() const { return m_propertiesMaps; }
  PropertiesMaps& propertiesMaps() { return m_propertiesMaps; }
  void setPropertiesMaps(PropertiesMaps maps) { m_propertiesMaps = std::move(maps); }

  bool operator==(const UserData& other) const
  {
    return (m_text == other.m_text && m_color == other.m_color && m_propertiesMaps == other.m_propertiesMaps);
  }

  bool operator!=(const UserData& other) const { return !operator==(other); }

private:
  std::string m_text;
  color_t m_color;
  PropertiesMaps m_propertiesMaps;
};

} // namespace doc
