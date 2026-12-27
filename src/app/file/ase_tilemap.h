// Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#pragma once

#include "doc/cel.h"
#include "doc/frame.h"
#include "doc/tileset.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <vector>

namespace doc
{
class Sprite;
}

namespace app
{

class AseReader;
class FileOp;

// Reads, rasterizes, and writes native .aseprite tilemaps (0x2023 + 0x2005 type 3).
// A tileset chunk may appear after cels referencing it, so cels store a placeholder
// image until rasterize() binds both the native TilemapData and cached raster Image.
class AseTilemaps
{
public:
  doc::Tileset* readTileset(AseReader& f, doc::Sprite* sprite);

  // Reads a "compressed tilemap" cel of a layer which uses "tilesetId".
  std::shared_ptr<doc::Cel> readCel(AseReader& f, doc::frame_t frame, uint32_t tilesetId, const doc::Sprite* sprite);

  // Must be called when a cel gets its own copy of another cel's image.
  void addCopy(const doc::Cel* source, const doc::Cel* copy);

  void rasterize(FileOp* fop, doc::Sprite* sprite);

  static void writeTilesetPayload(FILE* f, const doc::Sprite* sprite, const doc::Tileset& tileset);
  static void writeTilemapCelPayload(FILE* f, const doc::TilemapData& data);

private:
  struct Tilemap
  {
    uint32_t tilesetId;
    int width; // In tiles
    int height;
    uint32_t idMask;
    uint32_t xFlipMask;
    uint32_t yFlipMask;
    uint32_t diagonalFlipMask;
    std::vector<uint8_t> compressed;
    std::vector<doc::CelDataRef> targets; // Cel data which need the image + TilemapData
  };

  doc::ImageRef render(FileOp* fop, const doc::Sprite* sprite, Tilemap& tilemap, doc::TilemapData* outData);

  std::map<uint32_t, std::shared_ptr<doc::Tileset>> m_tilesets;
  std::vector<Tilemap> m_tilemaps;
  std::map<const doc::CelData*, std::size_t> m_tilemapOfData;
  uint64_t m_tilesetPixels = 0;
  bool m_warnedMissingTileset = false;
  bool m_warnedMissingTiles = false;
  bool m_warnedTileId = false;
};

} // namespace app
