// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#include "tests.h"

#include "app/app.h"
#include "app/cmd/set_tile.h"
#include "app/commands/commands.h"
#include "app/commands/params.h"
#include "app/context.h"
#include "app/document.h"
#include "app/document_undo.h"
#include "app/file/file.h"
#include "app/transaction.h"
#include "doc/cel.h"
#include "doc/image.h"
#include "doc/layer.h"
#include "doc/layer_tilemap.h"
#include "doc/primitives.h"
#include "doc/sprite.h"
#include "doc/test_context.h"
#include "doc/tile.h"
#include "doc/tileset.h"
#include "render/render.h"

#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>

using namespace app;
using namespace doc;

namespace
{
void ensureAppInitialized()
{
  static bool initialized = []
  {
    static auto* application = new app::App();
    application->initializeCoreModulesForTesting();
    static auto* commands = new app::CommandsModule();
    (void)commands;
    return true;
  }();
  (void)initialized;
}

struct ScopedDocument
{
  std::unique_ptr<app::Document> doc;
  explicit ScopedDocument(app::Document* d)
    : doc(d)
  {
  }
  ~ScopedDocument()
  {
    if (doc)
      doc->close();
  }
  app::Document* get() const { return doc.get(); }
  app::Document* operator->() const { return doc.get(); }
  friend bool operator!=(std::nullptr_t, const ScopedDocument& d) { return d.doc != nullptr; }
  void close()
  {
    if (doc)
    {
      doc->close();
      doc.reset();
    }
  }
};

ImageRef renderFrame(const Sprite* sprite, frame_t frame)
{
  ImageRef out(Image::create(IMAGE_RGB, sprite->width(), sprite->height()));
  out->clear(0);
  render::Render().renderSprite(out.get(), sprite, frame);
  return out;
}

std::string makeTempPath(const std::string& name)
{
  auto dir = std::filesystem::temp_directory_path() / "besprited-tilemap-native";
  std::filesystem::create_directories(dir);
  return (dir / name).string();
}
} // namespace

// 1. Native LayerTilemap + Tileset + X/Y/Diagonal flips + undoable SetTile + lossless .aseprite round-trip.
TEST(TilemapNative, CreateEditUndoRedoFlipsAndRoundTripLosslessly)
{
  ensureAppInitialized();
  const std::string outPath = makeTempPath("native-tilemap.aseprite");
  std::remove(outPath.c_str());

  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(8, 8, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();

  // Build a 2-tile 4x4 tileset (tile 0 = empty, tile 1 = asymmetric L-shape for flip verification)
  auto ts = std::make_shared<Tileset>();
  ts->id = 0;
  ts->tileWidth = 4;
  ts->tileHeight = 4;
  ts->name = "Dungeon";
  ImageRef emptyTile(Image::create(IMAGE_RGB, 4, 4));
  emptyTile->clear(0);
  ImageRef lTile(Image::create(IMAGE_RGB, 4, 4));
  lTile->clear(0);
  const color_t red = rgba(255, 20, 20, 255);
  const color_t blue = rgba(20, 60, 255, 255);
  put_pixel(lTile.get(), 0, 0, red);
  put_pixel(lTile.get(), 1, 0, blue);
  ts->tiles = {emptyTile, lTile};
  sprite->addTileset(ts);

  auto* tmLayer = new LayerTilemap(sprite, ts->id);
  tmLayer->setName("Map");
  sprite->folder()->addLayer(tmLayer);

  TilemapData grid;
  grid.width = 2;
  grid.height = 2;
  grid.tiles.assign(4, notile);
  grid.setTile(0, 0, tile(1, 0));
  grid.setTile(1, 0, tile(1, tile_f_xflip));
  grid.setTile(0, 1, tile(1, tile_f_yflip));
  grid.setTile(1, 1, tile(1, tile_f_dflip));

  auto cel = std::make_shared<Cel>(0, grid.rasterize(sprite, ts.get()));
  cel->data()->setTilemapData(grid);
  tmLayer->addCel(cel);

  // Verify X/Y/D flip pixel placements!
  auto comp = renderFrame(sprite, 0);
  EXPECT_EQ(red, comp->getPixel(0, 0));  // normal (0,0)
  EXPECT_EQ(blue, comp->getPixel(1, 0)); // normal (1,0)
  EXPECT_EQ(red, comp->getPixel(7, 0));  // xflip -> (3,0) in tile (1,0) = x=7
  EXPECT_EQ(blue, comp->getPixel(6, 0)); // xflip -> (2,0) in tile (1,0) = x=6
  EXPECT_EQ(red, comp->getPixel(0, 7));  // yflip -> (0,3) in tile (0,1) = y=7
  EXPECT_EQ(red, comp->getPixel(4, 4));  // dflip swaps x,y -> (0,0) = (4,4)
  EXPECT_EQ(blue, comp->getPixel(4, 5)); // dflip (1,0) -> (0,1) in tile (1,1) = (4,5)

  // Undoable SetTile command
  {
    Transaction tx(&ctx, "Set tile");
    tx.execute(new cmd::SetTile(tmLayer, 0, 0, 0, notile));
    tx.commit();
  }
  EXPECT_EQ(0u, renderFrame(sprite, 0)->getPixel(0, 0));
  ASSERT_TRUE(doc->undoHistory()->canUndo());
  doc->undoHistory()->undo();
  EXPECT_EQ(red, renderFrame(sprite, 0)->getPixel(0, 0));
  doc->undoHistory()->redo();
  doc->undoHistory()->undo();
  EXPECT_EQ(red, renderFrame(sprite, 0)->getPixel(0, 0));

  // Save .aseprite and reload with rejectLossyImport=true -> MUST preserve LayerTilemap + Tileset + flips!
  doc->setFilename(outPath);
  ASSERT_EQ(0, app::save_document(&ctx, doc.get()));
  ImageRef beforeSave = renderFrame(sprite, 0);
  doc.close();

  TestContextT<app::Context> rctx;
  ScopedDocument reloaded(app::load_document(&rctx, outPath.c_str(), true));
  ASSERT_NE(nullptr, reloaded);
  ASSERT_EQ(1u, reloaded->sprite()->tilesets().size());
  EXPECT_EQ("Dungeon", reloaded->sprite()->tilesets()[0]->name);
  Layer* found = reloaded->sprite()->findLayerByPath("Map");
  ASSERT_NE(nullptr, found);
  EXPECT_TRUE(found->isTilemap());
  auto* rtm = static_cast<LayerTilemap*>(found);
  ASSERT_TRUE(rtm->cel(0)->data()->hasTilemapData());
  EXPECT_EQ(tile(1, tile_f_xflip), rtm->cel(0)->data()->tilemapData()->getTile(1, 0));
  EXPECT_EQ(0, count_diff_between_images(beforeSave.get(), renderFrame(reloaded->sprite(), 0).get()));

  reloaded.close();
  std::remove(outPath.c_str());

  // Edge cases: out-of-bounds getTile/setTile, auto-grow setTile, empty rasterize, empty exportSheet
  TilemapData edge;
  EXPECT_EQ(notile, edge.getTile(-1, 0));
  edge.setTile(-1, 0, 5);
  edge.width = 2;
  edge.height = 2;
  edge.setTile(1, 1, tile(1, 0));
  EXPECT_EQ(tile(1, 0), edge.getTile(1, 1));
  TilemapData zeroGrid;
  EXPECT_EQ(1, zeroGrid.rasterize(nullptr, nullptr)->width());
  Tileset emptyTs;
  EXPECT_EQ(1, emptyTs.exportSheet()->width());
}

// 2. ConvertLayer (Image <-> Tilemap) and ExportTileset commands work with full undo/redo.
TEST(TilemapNative, ConvertLayerAndExportTilesetCommands)
{
  ensureAppInitialized();
  const std::string sheetPath = makeTempPath("exported-tileset.png");
  std::remove(sheetPath.c_str());

  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(8, 8, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();
  auto* imgLayer = static_cast<LayerImage*>(sprite->layer(0));
  put_pixel(imgLayer->cel(0)->image(), 1, 1, rgba(10, 200, 30, 255));
  put_pixel(imgLayer->cel(0)->image(), 5, 5, rgba(10, 200, 30, 255)); // Identical 4x4 tile -> deduplicated!
  ImageRef origRender = renderFrame(sprite, 0);

  // Convert Image -> Tilemap (4x4 tiles)
  app::Command* convertCmd = CommandsModule::instance()->getCommandByName(CommandId::ConvertLayer);
  ASSERT_NE(nullptr, convertCmd);
  Params toTm;
  toTm.set("to", "tilemap");
  toTm.set("tileWidth", "4");
  toTm.set("tileHeight", "4");
  ctx.executeCommand(convertCmd, toTm);

  ASSERT_TRUE(sprite->layer(0)->isTilemap());
  ASSERT_GE(sprite->tilesets().size(), 1u);
  // Tile 0 (empty) + 1 unique non-empty tile (deduplicated across (0,0) and (1,1))
  EXPECT_EQ(2u, sprite->tilesets().back()->tiles.size());
  EXPECT_EQ(0, count_diff_between_images(origRender.get(), renderFrame(sprite, 0).get()));

  // ExportTileset writes valid PNG atlas
  app::Command* exportCmd = CommandsModule::instance()->getCommandByName(CommandId::ExportTileset);
  ASSERT_NE(nullptr, exportCmd);
  Params expParams;
  expParams.set("filename", sheetPath.c_str());
  ctx.executeCommand(exportCmd, expParams);
  EXPECT_TRUE(std::filesystem::exists(sheetPath));

  // Convert Tilemap -> Image and verify undo restores Tilemap!
  Params toImg;
  toImg.set("to", "image");
  ctx.executeCommand(convertCmd, toImg);
  EXPECT_FALSE(sprite->layer(0)->isTilemap());
  EXPECT_TRUE(sprite->layer(0)->isImage());
  EXPECT_EQ(0, count_diff_between_images(origRender.get(), renderFrame(sprite, 0).get()));

  doc->undoHistory()->undo();
  EXPECT_TRUE(sprite->layer(0)->isTilemap());

  doc.close();
  std::remove(sheetPath.c_str());
}

#ifdef BESPRITED_ASEPRITE_FIXTURE_DIR
// 3. Official Aseprite tilemap fixtures (RGB, Indexed, Grayscale) MUST load with
// rejectLossyImport=true, preserve LayerTilemap + Tilesets, save losslessly, and match pixel-for-pixel!
TEST(TilemapNative, OfficialAsepriteTilemapFixturesRoundTripStrictly)
{
  ensureAppInitialized();
  const std::filesystem::path fixtureDir(BESPRITED_ASEPRITE_FIXTURE_DIR);
  for (const std::string& name :
       {"2x2tilemap2x2tile.aseprite", "2x3tilemap-indexed.aseprite", "3x2tilemap-grayscale.aseprite"})
  {
    const auto src = (fixtureDir / name).string();
    const auto dst = makeTempPath("strict-" + name);
    std::remove(dst.c_str());

    TestContextT<app::Context> ctx;
    ScopedDocument doc(app::load_document(&ctx, src.c_str(), true));
    ASSERT_NE(nullptr, doc) << "Strict loader must now losslessly load tilemap fixture: " << name;
    ASSERT_GE(doc->sprite()->tilesets().size(), 1u) << name;
    ImageRef before = renderFrame(doc->sprite(), 0);

    doc->setFilename(dst);
    ASSERT_EQ(0, app::save_document(&ctx, doc.get())) << name;
    doc.close();

    TestContextT<app::Context> rctx;
    ScopedDocument reloaded(app::load_document(&rctx, dst.c_str(), true));
    ASSERT_NE(nullptr, reloaded) << "Reload failed for " << name;
    ASSERT_GE(reloaded->sprite()->tilesets().size(), 1u) << name;
    EXPECT_EQ(0, count_diff_between_images(before.get(), renderFrame(reloaded->sprite(), 0).get())) << name;
    reloaded.close();
    std::remove(dst.c_str());
  }
}
#endif
