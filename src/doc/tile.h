// Besprited | Copyright (C) 2026 Veritaware
//
// This file is released under the terms of the MIT license.
// Read LICENSE.txt for more information.

#pragma once

#include <cstdint>

namespace doc
{

using tile_t = uint32_t;
using tile_index = uint32_t;
using tile_flags = uint32_t;

constexpr tile_t notile = 0;

constexpr tile_flags tile_f_xflip = 0x20000000u;
constexpr tile_flags tile_f_yflip = 0x40000000u;
constexpr tile_flags tile_f_dflip = 0x80000000u;
constexpr tile_flags tile_f_mask = 0xe0000000u;
constexpr tile_t tile_i_mask = 0x1fffffffu;

constexpr tile_index tile_geti(tile_t t)
{
  return t & tile_i_mask;
}

constexpr tile_flags tile_getf(tile_t t)
{
  return t & tile_f_mask;
}

constexpr tile_t tile(tile_index i, tile_flags f = 0)
{
  return (i & tile_i_mask) | (f & tile_f_mask);
}

} // namespace doc
