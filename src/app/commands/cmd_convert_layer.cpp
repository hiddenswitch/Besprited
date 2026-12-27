// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "app/commands/command.h"
#include "app/commands/params.h"
#include "app/context_access.h"
#include "app/document_api.h"
#include "app/transaction.h"
#include "doc/cel.h"
#include "doc/image.h"
#include "doc/layer.h"
#include "doc/layer_tilemap.h"
#include "doc/primitives.h"
#include "doc/sprite.h"
#include "doc/tileset.h"

#include <algorithm>
#include <memory>
#include <string>

namespace app
{
namespace
{
bool imagesEqual(const doc::Image* a, const doc::Image* b)
{
  if (!a || !b || a->pixelFormat() != b->pixelFormat() || a->width() != b->width() || a->height() != b->height())
    return false;
  return doc::count_diff_between_images(a, b) == 0;
}

bool imageIsEmpty(const doc::Image* img, doc::color_t mask)
{
  for (int y = 0; y < img->height(); ++y)
    for (int x = 0; x < img->width(); ++x)
      if (doc::get_pixel(img, x, y) != mask)
        return false;
  return true;
}
} // namespace

class ConvertLayerCommand : public Command
{
public:
  ConvertLayerCommand()
    : Command("ConvertLayer", "Convert Layer", CmdRecordableFlag)
  {
  }

protected:
  void onLoadParams(const Params& params) override
  {
    m_to = params.get("to");
    m_tileWidth = params.has_param("tileWidth") ? params.get_as<int>("tileWidth") : 16;
    m_tileHeight = params.has_param("tileHeight") ? params.get_as<int>("tileHeight") : 16;
  }

  bool onEnabled(Context* ctx) override
  {
    return ctx->checkFlags(ContextFlags::ActiveDocumentIsWritable | ContextFlags::HasActiveLayer);
  }

  void onExecute(Context* ctx) override
  {
    ContextWriter writer(ctx);
    doc::Sprite* sprite = writer.sprite();
    doc::Layer* active = writer.layer();
    if (!sprite || !active || !active->isImage())
      return;

    const bool wantTilemap = (m_to == "tilemap") || (m_to.empty() && !active->isTilemap());
    const bool wantImage = (m_to == "image") || (m_to.empty() && active->isTilemap());

    if (wantTilemap && !active->isTilemap())
    {
      const int tw = std::max(1, m_tileWidth);
      const int th = std::max(1, m_tileHeight);
      auto ts = std::make_shared<doc::Tileset>();
      uint32_t nextId = 0;
      for (const auto& existing : sprite->tilesets())
        if (existing)
          nextId = std::max(nextId, existing->id + 1);
      ts->id = nextId;
      ts->tileWidth = tw;
      ts->tileHeight = th;
      ts->name = active->name() + " Tileset";

      doc::ImageRef emptyTile(doc::Image::create(sprite->pixelFormat(), tw, th));
      emptyTile->setMaskColor(sprite->transparentColor());
      doc::clear_image(emptyTile.get(), sprite->transparentColor());
      ts->tiles.push_back(emptyTile);

      auto* srcLayer = static_cast<doc::LayerImage*>(active);
      auto* tmLayer = new doc::LayerTilemap(sprite, ts->id);
      tmLayer->setName(srcLayer->name());
      tmLayer->setFlags(srcLayer->flags());
      tmLayer->setOpacity(srcLayer->opacity());
      tmLayer->setBlendMode(srcLayer->blendMode());
      tmLayer->setUserData(srcLayer->userData());

      for (doc::frame_t f = 0; f < sprite->totalFrames(); ++f)
      {
        auto cel = srcLayer->cel(f);
        if (!cel || !cel->image())
          continue;
        const doc::Image* img = cel->image();
        const int gw = (img->width() + tw - 1) / tw;
        const int gh = (img->height() + th - 1) / th;
        doc::TilemapData grid;
        grid.width = gw;
        grid.height = gh;
        grid.tiles.assign(size_t(gw) * size_t(gh), doc::notile);

        for (int ty = 0; ty < gh; ++ty)
        {
          for (int tx = 0; tx < gw; ++tx)
          {
            doc::ImageRef tileImg(doc::Image::create(sprite->pixelFormat(), tw, th));
            tileImg->setMaskColor(sprite->transparentColor());
            doc::clear_image(tileImg.get(), sprite->transparentColor());
            for (int py = 0; py < th; ++py)
            {
              const int sy = ty * th + py;
              if (sy >= img->height())
                continue;
              for (int px = 0; px < tw; ++px)
              {
                const int sx = tx * tw + px;
                if (sx < img->width())
                  doc::put_pixel(tileImg.get(), px, py, doc::get_pixel(img, sx, sy));
              }
            }
            if (imageIsEmpty(tileImg.get(), sprite->transparentColor()))
            {
              grid.setTile(tx, ty, doc::notile);
              continue;
            }
            doc::tile_index matched = 0;
            for (size_t i = 1; i < ts->tiles.size(); ++i)
            {
              if (imagesEqual(ts->tiles[i].get(), tileImg.get()))
              {
                matched = doc::tile_index(i);
                break;
              }
            }
            if (matched == 0)
            {
              matched = doc::tile_index(ts->tiles.size());
              ts->tiles.push_back(tileImg);
            }
            grid.setTile(tx, ty, doc::tile(matched, 0));
          }
        }
        auto newCel = std::make_shared<doc::Cel>(f, grid.rasterize(sprite, ts.get()));
        newCel->setPosition(cel->position());
        newCel->setOpacity(cel->opacity());
        newCel->data()->setUserData(cel->data()->userData());
        newCel->data()->setTilemapData(std::move(grid));
        tmLayer->addCel(newCel);
      }

      sprite->addTileset(ts);
      Transaction tx(writer.context(), "Convert to Tilemap", ModifyDocument);
      DocumentApi api = writer.document()->getApi(tx);
      api.addLayer(srcLayer->parent(), tmLayer, srcLayer);
      api.removeLayer(srcLayer);
      tx.commit();
    }
    else if (wantImage && active->isTilemap())
    {
      auto* tmLayer = static_cast<doc::LayerTilemap*>(active);
      auto* imgLayer = new doc::LayerImage(sprite);
      imgLayer->setName(tmLayer->name());
      imgLayer->setFlags(tmLayer->flags());
      imgLayer->setOpacity(tmLayer->opacity());
      imgLayer->setBlendMode(tmLayer->blendMode());
      imgLayer->setUserData(tmLayer->userData());

      for (doc::frame_t f = 0; f < sprite->totalFrames(); ++f)
      {
        auto cel = tmLayer->cel(f);
        if (!cel || !cel->image())
          continue;
        doc::ImageRef copy(doc::Image::createCopy(cel->image()));
        auto newCel = std::make_shared<doc::Cel>(f, copy);
        newCel->setPosition(cel->position());
        newCel->setOpacity(cel->opacity());
        newCel->data()->setUserData(cel->data()->userData());
        imgLayer->addCel(newCel);
      }

      Transaction tx(writer.context(), "Convert to Image Layer", ModifyDocument);
      DocumentApi api = writer.document()->getApi(tx);
      api.addLayer(tmLayer->parent(), imgLayer, tmLayer);
      api.removeLayer(tmLayer);
      tx.commit();
    }
  }

private:
  std::string m_to;
  int m_tileWidth = 16;
  int m_tileHeight = 16;
};

std::unique_ptr<Command> CommandFactory::createConvertLayerCommand()
{
  return std::make_unique<ConvertLayerCommand>();
}

} // namespace app
