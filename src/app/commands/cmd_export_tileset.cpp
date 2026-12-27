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
#include "app/document.h"
#include "app/file/file.h"
#include "doc/cel.h"
#include "doc/image.h"
#include "doc/layer.h"
#include "doc/layer_tilemap.h"
#include "doc/palette.h"
#include "doc/sprite.h"
#include "doc/tileset.h"

#include <memory>
#include <string>

namespace app
{

class ExportTilesetCommand : public Command
{
public:
  ExportTilesetCommand()
    : Command("ExportTileset", "Export Tileset", CmdUIOnlyFlag)
  {
  }

protected:
  void onLoadParams(const Params& params) override
  {
    m_filename = params.get("filename");
    m_columns = params.has_param("columns") ? params.get_as<int>("columns") : 0;
  }

  bool onEnabled(Context* ctx) override
  {
    return ctx->checkFlags(ContextFlags::ActiveDocumentIsReadable);
  }

  void onExecute(Context* ctx) override
  {
    ContextReader reader(ctx);
    const doc::Sprite* sprite = reader.sprite();
    if (!sprite || m_filename.empty())
      return;

    const doc::Tileset* ts = nullptr;
    if (const doc::Layer* layer = reader.layer(); layer && layer->isTilemap())
      ts = static_cast<const doc::LayerTilemap*>(layer)->tileset();
    if (!ts && !sprite->tilesets().empty())
      ts = sprite->tilesets().front().get();
    if (!ts)
      return;

    doc::ImageRef sheet = ts->exportSheet(m_columns);
    std::unique_ptr<doc::Sprite> tmpSprite(
        doc::Sprite::createBasicSprite(sprite->pixelFormat(), sheet->width(), sheet->height(), 256));
    if (const doc::Palette* pal = sprite->palette(0))
      tmpSprite->setPalette(*pal, true);
    tmpSprite->setTransparentColor(sprite->transparentColor());
    static_cast<doc::LayerImage*>(tmpSprite->layer(0))->cel(0)->data()->setImage(sheet);

    std::unique_ptr<app::Document> tmpDoc(new app::Document(tmpSprite.release()));
    tmpDoc->setFilename(m_filename);
    app::save_document(ctx, tmpDoc.get());
  }

private:
  std::string m_filename;
  int m_columns = 0;
};

std::unique_ptr<Command> CommandFactory::createExportTilesetCommand()
{
  return std::make_unique<ExportTilesetCommand>();
}

} // namespace app
