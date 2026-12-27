// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#pragma once

#include "app/cmd.h"
#include "app/cmd/with_layer.h"
#include "doc/frame.h"
#include "doc/tile.h"

namespace doc
{
class LayerTilemap;
}

namespace app::cmd
{

class SetTile : public Cmd, public WithLayer
{
public:
  SetTile(doc::LayerTilemap* layer, doc::frame_t frame, int tx, int ty, doc::tile_t newTile);

protected:
  void onExecute() override;
  void onUndo() override;
  void onRedo() override;
  size_t onMemSize() const override { return sizeof(*this); }

private:
  void apply(doc::tile_t value);

  doc::frame_t m_frame;
  int m_tx;
  int m_ty;
  doc::tile_t m_oldTile;
  doc::tile_t m_newTile;
};

} // namespace app::cmd
