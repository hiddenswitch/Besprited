// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#pragma once

#include "base/signal.h"
#include "doc/tile.h"
#include "ui/widget.h"

namespace doc
{
class Palette;
struct Tileset;
} // namespace doc

namespace app
{

// Interactive tile picker grid displayed in ColorBar when a LayerTilemap is active.
class TilesetView : public ui::Widget
{
public:
  TilesetView();

  void setTileset(const doc::Tileset* tileset, const doc::Palette* palette);
  const doc::Tileset* tileset() const { return m_tileset; }

  doc::tile_t selectedTile() const { return m_selectedTile; }
  void setSelectedTile(doc::tile_t tile);

  int tileIndexAtPoint(const gfx::Point& localPos) const;

  base::Signal1<void, doc::tile_t> SelectedTileChange;

protected:
  bool onProcessMessage(ui::Message* msg) override;
  void onSizeHint(ui::SizeHintEvent& ev) override;
  void onPaint(ui::PaintEvent& ev) override;

private:
  int cellSize() const;
  int columns() const;

  const doc::Tileset* m_tileset = nullptr;
  const doc::Palette* m_palette = nullptr;
  doc::tile_t m_selectedTile = 1;
  int m_hotTile = -1;
};

} // namespace app
