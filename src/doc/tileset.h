// Besprited | Copyright (C) 2026 Veritaware
//
// This file is released under the terms of the MIT license.
// Read LICENSE.txt for more information.

#pragma once

#include "doc/image_ref.h"
#include "doc/tile.h"
#include "doc/user_data.h"

#include <cstdint>
#include <string>
#include <vector>

namespace doc
{
class Sprite;

struct ExternalFileEntry
{
  uint32_t id = 0;
  uint8_t type = 0; // 0 = external palette, 1 = external tileset, 2 = extension properties, 3 = tile management plugin
  std::string filename;

  bool operator==(const ExternalFileEntry& other) const = default;
};

struct Tileset
{
  static constexpr uint32_t kFlagExternalFile = 1;
  static constexpr uint32_t kFlagEmbeddedTiles = 2;
  static constexpr uint32_t kFlagZeroIsEmpty = 4;
  static constexpr uint32_t kFlagMatchXFlip = 8;
  static constexpr uint32_t kFlagMatchYFlip = 16;
  static constexpr uint32_t kFlagMatchDFlip = 32;

  uint32_t id = 0;
  uint32_t flags = kFlagEmbeddedTiles | kFlagZeroIsEmpty;
  int tileWidth = 0;
  int tileHeight = 0;
  int16_t baseIndex = 1;
  std::string name;
  uint32_t externalFileId = 0;
  uint32_t externalTilesetId = 0;
  std::vector<ImageRef> tiles;
  UserData userData;
  std::vector<UserData> tileUserData;

  bool zeroIsEmpty() const { return (flags & kFlagZeroIsEmpty) != 0; }
  ImageRef exportSheet(int columns = 0) const;
};

struct TilemapData
{
  int width = 0;  // In tiles
  int height = 0; // In tiles
  uint32_t idMask = tile_i_mask;
  uint32_t xFlipMask = tile_f_xflip;
  uint32_t yFlipMask = tile_f_yflip;
  uint32_t diagonalFlipMask = tile_f_dflip;
  std::vector<tile_t> tiles;

  tile_t getTile(int tx, int ty) const;
  void setTile(int tx, int ty, tile_t value);
  ImageRef rasterize(const Sprite* sprite, const Tileset* tileset) const;

  bool operator==(const TilemapData& other) const = default;
};

} // namespace doc
