// Besprited | Copyright (C) 2026 Veritaware
//
// This file is released under the terms of the MIT license.
// Read LICENSE.txt for more information.

#include "doc/tileset.h"

#include "doc/image.h"
#include "doc/primitives.h"
#include "doc/sprite.h"

#include <algorithm>
#include <cmath>

namespace doc
{

tile_t TilemapData::getTile(int tx, int ty) const
{
  if (tx < 0 || ty < 0 || tx >= width || ty >= height)
    return notile;
  const size_t idx = size_t(ty) * size_t(width) + size_t(tx);
  return idx < tiles.size() ? tiles[idx] : notile;
}

void TilemapData::setTile(int tx, int ty, tile_t value)
{
  if (tx < 0 || ty < 0 || tx >= width || ty >= height)
    return;
  const size_t needed = size_t(width) * size_t(height);
  if (tiles.size() < needed)
    tiles.resize(needed, notile);
  tiles[size_t(ty) * size_t(width) + size_t(tx)] = value;
}

ImageRef TilemapData::rasterize(const Sprite* sprite, const Tileset* tileset) const
{
  if (!sprite || !tileset || width <= 0 || height <= 0 || tileset->tileWidth <= 0 || tileset->tileHeight <= 0)
  {
    ImageRef empty(Image::create(sprite ? sprite->pixelFormat() : IMAGE_RGB, 1, 1));
    if (sprite)
    {
      empty->setMaskColor(sprite->transparentColor());
      clear_image(empty.get(), sprite->transparentColor());
    }
    return empty;
  }

  const int tw = tileset->tileWidth;
  const int th = tileset->tileHeight;
  ImageRef out(Image::create(sprite->pixelFormat(), width * tw, height * th));
  out->setMaskColor(sprite->transparentColor());
  clear_image(out.get(), sprite->transparentColor());

  const uint32_t emptyTileId = tileset->zeroIsEmpty() ? 0u : 0xffffffffu;
  for (int ty = 0; ty < height; ++ty)
  {
    for (int tx = 0; tx < width; ++tx)
    {
      const tile_t raw = getTile(tx, ty);
      const uint32_t tid = raw & idMask;
      if (tid == emptyTileId || tid >= tileset->tiles.size() || !tileset->tiles[tid])
        continue;

      const Image* src = tileset->tiles[tid].get();
      const bool xFlip = (raw & xFlipMask) != 0;
      const bool yFlip = (raw & yFlipMask) != 0;
      const bool dFlip = (raw & diagonalFlipMask) != 0;
      const int dstX0 = tx * tw;
      const int dstY0 = ty * th;

      for (int py = 0; py < th; ++py)
      {
        for (int px = 0; px < tw; ++px)
        {
          // Aseprite applies diagonal flip (transpose), then X/Y flips on the destination coordinates.
          int sx = xFlip ? (tw - 1 - px) : px;
          int sy = yFlip ? (th - 1 - py) : py;
          if (dFlip)
            std::swap(sx, sy);
          if (sx >= 0 && sy >= 0 && sx < src->width() && sy < src->height())
            put_pixel(out.get(), dstX0 + px, dstY0 + py, get_pixel(src, sx, sy));
        }
      }
    }
  }
  return out;
}

ImageRef Tileset::exportSheet(int columns) const
{
  const int count = int(tiles.size());
  if (count <= 0 || tileWidth <= 0 || tileHeight <= 0)
    return ImageRef(Image::create(IMAGE_RGB, 1, 1));

  const PixelFormat fmt = tiles[0] ? tiles[0]->pixelFormat() : IMAGE_RGB;
  const int cols = columns > 0 ? columns : std::max(1, int(std::ceil(std::sqrt(double(count)))));
  const int rows = (count + cols - 1) / cols;

  ImageRef sheet(Image::create(fmt, cols * tileWidth, rows * tileHeight));
  if (tiles[0])
    sheet->setMaskColor(tiles[0]->maskColor());
  clear_image(sheet.get(), sheet->maskColor());

  for (int i = 0; i < count; ++i)
  {
    if (!tiles[i])
      continue;
    const int cx = (i % cols) * tileWidth;
    const int cy = (i / cols) * tileHeight;
    copy_image(sheet.get(), tiles[i].get(), cx, cy);
  }
  return sheet;
}

} // namespace doc
