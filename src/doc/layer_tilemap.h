// Besprited | Copyright (C) 2026 Veritaware
//
// This file is released under the terms of the MIT license.
// Read LICENSE.txt for more information.

#pragma once

#include "doc/cel.h"
#include "doc/layer.h"
#include "doc/sprite.h"
#include "doc/tileset.h"

#include <cstdint>

namespace doc
{

class LayerTilemap : public LayerImage
{
public:
  LayerTilemap(Sprite* sprite, uint32_t tilesetId)
    : LayerImage(ObjectType::LayerTilemap, sprite)
    , m_tilesetId(tilesetId)
  {
  }

  uint32_t tilesetIndex() const { return m_tilesetId; }
  void setTilesetIndex(uint32_t id) { m_tilesetId = id; }

  Tileset* tileset() const { return sprite() ? sprite()->findTileset(m_tilesetId) : nullptr; }

  void refreshCelImage(Cel* cel) const
  {
    if (!cel || !cel->data() || !cel->data()->hasTilemapData())
      return;
    if (auto* ts = tileset())
      cel->data()->setImage(cel->data()->tilemapData()->rasterize(sprite(), ts));
  }

private:
  uint32_t m_tilesetId = 0;
};

} // namespace doc
