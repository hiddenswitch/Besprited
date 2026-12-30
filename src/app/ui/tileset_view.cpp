// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "app/ui/tileset_view.h"

#include "app/ui/skin/skin_theme.h"
#include "doc/image.h"
#include "doc/palette.h"
#include "doc/primitives.h"
#include "doc/tileset.h"
#include "ui/graphics.h"
#include "ui/message.h"
#include "ui/paint_event.h"
#include "ui/size_hint_event.h"
#include "ui/system.h"

#include <algorithm>

namespace app
{

TilesetView::TilesetView()
  : ui::Widget(ui::kGenericWidget)
{
  setFocusStop(true);
}

void TilesetView::setTileset(const doc::Tileset* tileset, const doc::Palette* palette)
{
  m_tileset = tileset;
  m_palette = palette;
  if (m_tileset && m_selectedTile >= m_tileset->tiles.size())
    m_selectedTile = m_tileset->tiles.size() > 1 ? 1u : 0u;
  invalidate();
}

void TilesetView::setSelectedTile(doc::tile_t tile)
{
  if (m_tileset && tile >= m_tileset->tiles.size())
    return;
  if (m_selectedTile != tile)
  {
    m_selectedTile = tile;
    SelectedTileChange(m_selectedTile);
    invalidate();
  }
}

int TilesetView::cellSize() const
{
  return 18 * ui::guiscale();
}

int TilesetView::columns() const
{
  const int cs = cellSize();
  const int w = std::max(cs, bounds().w);
  return std::max(1, w / cs);
}

int TilesetView::tileIndexAtPoint(const gfx::Point& localPos) const
{
  if (!m_tileset || m_tileset->tiles.empty())
    return -1;
  const int cs = cellSize();
  if (localPos.x < 0 || localPos.y < 0)
    return -1;
  const int cols = columns();
  const int cx = localPos.x / cs;
  const int cy = localPos.y / cs;
  if (cx < 0 || cx >= cols)
    return -1;
  const int idx = cy * cols + cx;
  if (idx < 0 || idx >= int(m_tileset->tiles.size()))
    return -1;
  return idx;
}

bool TilesetView::onProcessMessage(ui::Message* msg)
{
  switch (msg->type())
  {
  case ui::kMouseMoveMessage:
  {
    const auto* mouseMsg = static_cast<const ui::MouseMessage*>(msg);
    const int idx = tileIndexAtPoint(mouseMsg->position() - bounds().origin());
    if (idx != m_hotTile)
    {
      m_hotTile = idx;
      invalidate();
    }
    break;
  }
  case ui::kMouseLeaveMessage:
    if (m_hotTile != -1)
    {
      m_hotTile = -1;
      invalidate();
    }
    break;
  case ui::kMouseDownMessage:
  {
    const auto* mouseMsg = static_cast<const ui::MouseMessage*>(msg);
    const int idx = tileIndexAtPoint(mouseMsg->position() - bounds().origin());
    if (idx >= 0)
    {
      setSelectedTile(static_cast<doc::tile_t>(idx));
      return true;
    }
    break;
  }
  default:
    break;
  }
  return Widget::onProcessMessage(msg);
}

void TilesetView::onSizeHint(ui::SizeHintEvent& ev)
{
  const int cs = cellSize();
  const int count = m_tileset ? int(m_tileset->tiles.size()) : 0;
  const int cols = std::max(1, std::min(4, count));
  const int rows = count > 0 ? std::min(4, (count + cols - 1) / cols) : 0;
  ev.setSizeHint(gfx::Size(cols * cs, rows * cs));
}

void TilesetView::onPaint(ui::PaintEvent& ev)
{
  ui::Graphics* g = ev.graphics();
  auto* theme = static_cast<skin::SkinTheme*>(this->theme());
  const gfx::Rect rc = clientBounds();
  g->fillRect(theme->colors.face(), rc);

  if (!m_tileset || m_tileset->tiles.empty())
    return;

  const int s = ui::guiscale();
  const int cs = cellSize();
  const int cols = columns();
  const int pad = 2 * s;
  const int inner = std::max(1, cs - 2 * pad);

  for (size_t i = 0; i < m_tileset->tiles.size(); ++i)
  {
    const int col = int(i) % cols;
    const int row = int(i) / cols;
    const gfx::Rect cell(col * cs, row * cs, cs, cs);
    if (cell.y >= rc.h)
      break;

    // Subtle checkerboard backing for tile cell
    g->fillRect(gfx::rgba(48, 48, 56, 255), cell);

    const auto& img = m_tileset->tiles[i];
    if (img && img->width() > 0 && img->height() > 0)
    {
      for (int py = 0; py < inner; ++py)
      {
        const int sy = (py * img->height()) / inner;
        for (int px = 0; px < inner; ++px)
        {
          const int sx = (px * img->width()) / inner;
          doc::color_t c = doc::get_pixel(img.get(), sx, sy);
          if (img->pixelFormat() == doc::IMAGE_INDEXED)
            c = (c == img->maskColor()) ? 0 : (m_palette ? m_palette->getEntry(int(c)) : 0);
          else if (img->pixelFormat() == doc::IMAGE_GRAYSCALE)
          {
            const int v = doc::graya_getv(c);
            c = doc::rgba(v, v, v, doc::graya_geta(c));
          }
          if (doc::rgba_geta(c) > 0)
            g->putPixel(gfx::rgba(doc::rgba_getr(c), doc::rgba_getg(c), doc::rgba_getb(c), doc::rgba_geta(c)),
                        cell.x + pad + px, cell.y + pad + py);
        }
      }
    }

    if (static_cast<doc::tile_t>(i) == m_selectedTile)
      g->drawRect(gfx::rgba(255, 220, 60, 255), cell);
    else if (int(i) == m_hotTile)
      g->drawRect(gfx::rgba(160, 200, 255, 220), cell);
    else
      g->drawRect(gfx::rgba(24, 24, 30, 180), cell);
  }
}

} // namespace app
