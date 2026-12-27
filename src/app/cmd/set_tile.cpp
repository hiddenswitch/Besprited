// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "app/cmd/set_tile.h"

#include "doc/cel.h"
#include "doc/layer_tilemap.h"

namespace app::cmd
{

SetTile::SetTile(doc::LayerTilemap* layer, doc::frame_t frame, int tx, int ty, doc::tile_t newTile)
  : WithLayer(layer)
  , m_frame(frame)
  , m_tx(tx)
  , m_ty(ty)
  , m_oldTile(doc::notile)
  , m_newTile(newTile)
{
  if (auto cel = layer ? layer->cel(frame) : nullptr; cel && cel->data() && cel->data()->hasTilemapData())
    m_oldTile = cel->data()->tilemapData()->getTile(tx, ty);
}

void SetTile::apply(doc::tile_t value)
{
  auto* tm = dynamic_cast<doc::LayerTilemap*>(layer());
  if (!tm)
    return;
  auto cel = tm->cel(m_frame);
  if (!cel || !cel->data() || !cel->data()->hasTilemapData())
    return;
  cel->data()->tilemapData()->setTile(m_tx, m_ty, value);
  tm->refreshCelImage(cel.get());
}

void SetTile::onExecute()
{
  apply(m_newTile);
}

void SetTile::onUndo()
{
  apply(m_oldTile);
}

void SetTile::onRedo()
{
  apply(m_newTile);
}

} // namespace app::cmd
