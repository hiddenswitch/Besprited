// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#include "tests.h"

#include "app/app.h"
#include "app/context.h"
#include "app/document.h"
#include "app/document_engine.h"
#include "app/luau_runner.h"
#include "doc/cel.h"
#include "doc/frame_tag.h"
#include "doc/image.h"
#include "doc/layer.h"
#include "doc/layer_tilemap.h"
#include "doc/palette.h"
#include "doc/primitives.h"
#include "doc/sprite.h"
#include "doc/test_context.h"
#include "doc/tileset.h"
#include "render/render.h"

#include <chrono>
#include <memory>
#include <sstream>
#include <stdexcept>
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
  app::Document* operator->() const { return doc.get(); }
};
} // namespace

// 1. Full Luau drawing workflow: gradual types, compound +=, bit32, buffer,
// groups/layers/frames/tags/cels/saveAs exports, applied via DocumentEngine::structure + undo/redo.
TEST(LuauRunner, DrawingWorkflowWithLuauTypesBit32AndBufferAppliesAndUndoesCleanly)
{
  ensureAppInitialized();
  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(32, 32, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();

  LuauRequest req;
  req.filename = "hero.aseprite";
  req.params["greeting"] = "luau";
  req.source = R"LUAU(
    -- Gradual types, compound assignment, bit32, buffer, and string interpolation!
    local s = app.activeSprite
    assert(os == nil and io == nil and require == nil and debug == nil and __besprited_exec == nil)
    assert(_VERSION == "Luau")
    local count: number = 0
    for i = 1, 3 do
      count += i
    end
    local packed: number = bit32.bor(200, bit32.lshift(10, 8), bit32.lshift(20, 16), bit32.lshift(255, 24))
    local b = buffer.create(4)
    buffer.writeu32(b, 0, packed)
    assert(buffer.readu32(b, 0) == packed)
    print(_VERSION, count, app.params.greeting)

    app.activeImage:drawPixel(3, 4, packed)
    local g = s:newGroup()
    g.name = "FX"
    local l = s:newLayer(g)
    l.name = "Glow"
    local f = s:newFrame()
    f.duration = 0.2
    local im = Image(4, 4)
    im:clear(Color(19, 51, 78, 255))
    s:newCel(l, f, im, Point(2, 2))
    local tag = s:newTag(1, 2)
    tag.name = "Walk"
    tag.repeats = 2
    local preview = Image(s.spec)
    preview:drawSprite(s, 1)
    preview:saveAs("preview.png")
    s:saveAs()
  )LUAU";

  const LuauResult res = runLuauDrawingScript(sprite, req);
  EXPECT_EQ("Luau\t6\tluau", res.stdoutText);
  EXPECT_TRUE(res.saveRequested);
  EXPECT_FALSE(res.plan.empty());
  ASSERT_EQ(1u, res.exports.size());
  EXPECT_EQ(32, res.exports[0].width);
  EXPECT_EQ(32, res.exports[0].height);
  EXPECT_EQ(size_t(32 * 32 * 4), res.exports[0].rgba.size());
  EXPECT_GT(res.stats.memoryPeakBytes, 0u);

  // Execute the generated declarative plan through DocumentEngine::structure
  DocumentEngine engine(ctx);
  {
    std::istringstream apply("S1 1 script -1 -1 -1 -1 -1 -1 " + res.plan);
    engine.structure(apply, true);
  }
  EXPECT_EQ(LayerIndex(3), sprite->countLayers());
  EXPECT_EQ(2, sprite->totalFrames());
  EXPECT_EQ(200, sprite->frameDuration(1));
  ASSERT_EQ(1u, sprite->frameTags().size());
  EXPECT_EQ("Walk", (*sprite->frameTags().begin())->name());

  // Undo restores exact pre-script structure
  {
    std::istringstream u("S1 2 undo 1 -1 -1 -1 -1 -1 ");
    engine.structure(u, true);
  }
  EXPECT_EQ(LayerIndex(1), sprite->countLayers());
  EXPECT_EQ(1, sprite->totalFrames());
  EXPECT_EQ(0u, sprite->frameTags().size());
}

// 2. Anti-DoS: Infinite loop is stopped deterministically by Luau instruction/time budget.
TEST(LuauRunner, AntiDoSStopsInfiniteLoopWithinBudget)
{
  ensureAppInitialized();
  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(16, 16, ColorMode::RGB)));

  LuauRequest req;
  req.limits.maxInterruptTicks = 50000u;
  req.limits.maxWallMs = 500;
  req.source = "while true do end";

  const auto t0 = std::chrono::steady_clock::now();
  try
  {
    (void)runLuauDrawingScript(doc->sprite(), req);
    FAIL() << "Expected infinite loop to be terminated by budget";
  }
  catch (const std::runtime_error& e)
  {
    const std::string msg = e.what();
    EXPECT_TRUE(msg.find("budget") != std::string::npos || msg.find("time") != std::string::npos) << msg;
  }
  const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  EXPECT_LT(ms, 1000) << "Infinite loop took too long to interrupt: " << ms << "ms";
}

// 3. Anti-DoS: Memory bomb (string/table growth) hits hard lua_Alloc cap without crashing process.
TEST(LuauRunner, AntiDoSStopsMemoryBombCleanly)
{
  ensureAppInitialized();
  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(16, 16, ColorMode::RGB)));

  LuauRequest req;
  req.limits.maxMemoryBytes = 4u * 1024u * 1024u; // 4 MiB tight cap
  req.source = R"LUAU(
    local t = {}
    local chunk = string.rep("A", 65536)
    for i = 1, 1000 do
      t[i] = chunk .. tostring(i)
    end
  )LUAU";

  try
  {
    (void)runLuauDrawingScript(doc->sprite(), req);
    FAIL() << "Expected memory bomb to fail with memory limit exceeded";
  }
  catch (const std::runtime_error& e)
  {
    const std::string msg = e.what();
    EXPECT_NE(std::string::npos, msg.find("memory")) << msg;
  }
}

// 4. Anti-DoS: Deep recursion, oversized Image allocation, and frozen stdlib tamper attempts fail cleanly.
TEST(LuauRunner, AntiDoSBlocksRecursionOversizedImagesAndSandboxTampering)
{
  ensureAppInitialized();
  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(16, 16, ColorMode::RGB)));

  for (const char* script : {
           "local function f(n) return f(n + 1) + 1 end f(1)",
           "local huge = Image(4096, 4096)",
           "table.insert = function() end",
           "math.floor = function() return 0 end",
       })
  {
    LuauRequest req;
    req.limits.maxInterruptTicks = 200000u;
    req.source = script;
    EXPECT_THROW((void)runLuauDrawingScript(doc->sprite(), req), std::runtime_error) << "Script should fail: " << script;
  }
}

// 5. Indexed sprite hydration via binary Luau buffer + palette modification round-trip.
TEST(LuauRunner, IndexedSpriteBinaryBufferAndPaletteMutation)
{
  ensureAppInitialized();
  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(8, 8, ColorMode::INDEXED)));
  Sprite* sprite = doc->sprite();
  sprite->setTransparentColor(3);
  Palette* pal = sprite->palette(0);
  pal->resize(8);
  pal->setEntry(1, rgba(200, 10, 10, 255));
  pal->setEntry(3, rgba(0, 0, 0, 0));
  sprite->layer(0)->cel(0)->image()->clear(3);
  put_pixel(sprite->layer(0)->cel(0)->image(), 2, 2, 1);

  LuauRequest req;
  req.source = R"LUAU(
    local s = app.activeSprite
    assert(s.transparentColor == 3)
    assert(app.activeImage:getPixel(2, 2) == 1)
    assert(app.activeImage:getPixel(0, 0) == 3)
    s.palettes[1]:setColor(2, Color(10, 220, 80, 255))
    app.activeImage:drawPixel(4, 4, 2)
  )LUAU";

  const LuauResult res = runLuauDrawingScript(sprite, req);
  EXPECT_FALSE(res.plan.empty());

  DocumentEngine engine(ctx);
  std::istringstream apply("S1 1 script -1 -1 -1 -1 -1 -1 " + res.plan);
  engine.structure(apply, true);

  EXPECT_EQ(2u, sprite->layer(0)->cel(0)->image()->getPixel(4 - sprite->layer(0)->cel(0)->x(),
                                                           4 - sprite->layer(0)->cel(0)->y()));
  EXPECT_EQ(rgba(10, 220, 80, 255), sprite->palette(0)->entry(2));
}

// 6. Full Luau runtime surface: indexed drawSprite, shrinkBounds, saveAs, validation errors & wall timeout.
TEST(LuauRunner, IndexedDrawSpriteShrinkBoundsValidationAndWallTimeout)
{
  ensureAppInitialized();
  TestContextT<app::Context> ctx;
  ScopedDocument idxDoc(static_cast<app::Document*>(ctx.documents().add(16, 16, ColorMode::INDEXED)));
  Sprite* sprite = idxDoc->sprite();
  auto pal = Palette::create(4);
  pal->setEntry(0, rgba(0, 0, 0, 0));
  pal->setEntry(1, rgba(255, 0, 0, 255));
  pal->setEntry(2, rgba(0, 255, 0, 255));
  pal->setEntry(3, rgba(0, 0, 255, 255));
  sprite->setPalette(*pal, true);
  sprite->setTransparentColor(0);

  LuauRequest req;
  req.source = R"LUAU(
    local s = app.activeSprite
    local c = s:newCel(s.layers[1], 1)
    c.image:drawPixel(2, 3, Color{ index = 1 })
    c.image:drawPixel(4, 5, 2)
    local b = c.image:shrinkBounds()
    assert(b.x == 2 and b.y == 3 and b.width == 3 and b.height == 3)
    local flat = Image(s.width, s.height, ColorMode.RGB)
    flat:drawSprite(s, 1)
    assert(app.pixelColor.rgbaR(flat:getPixel(2, 3)) == 255)
    flat:saveAs({ palette = s.palettes[1] })
    s.transparentColor = 0
  )LUAU";
  auto res = runLuauDrawingScript(sprite, req);
  EXPECT_EQ(1u, res.exports.size());
  EXPECT_FALSE(res.plan.empty());

  EXPECT_THROW(runLuauDrawingScript(nullptr, req), std::runtime_error);
  LuauRequest emptySrc;
  emptySrc.source = "";
  EXPECT_THROW(runLuauDrawingScript(sprite, emptySrc), std::runtime_error);
  LuauRequest badFrame = req;
  badFrame.activeFrame = 99;
  EXPECT_THROW(runLuauDrawingScript(sprite, badFrame), std::runtime_error);
  LuauRequest badLayer = req;
  badLayer.activeLayer = 99;
  EXPECT_THROW(runLuauDrawingScript(sprite, badLayer), std::runtime_error);

  ScopedDocument grayDoc(static_cast<app::Document*>(ctx.documents().add(8, 8, ColorMode::GRAYSCALE)));
  EXPECT_THROW(runLuauDrawingScript(grayDoc->sprite(), req), std::runtime_error);

  LuauRequest slowReq;
  slowReq.source = "local x = 0; while true do x += 1 end";
  slowReq.limits.maxInterruptTicks = 500'000'000;
  slowReq.limits.maxWallMs = 2;
  EXPECT_THROW(runLuauDrawingScript(sprite, slowReq), std::runtime_error);
}

// 7. Snapshot pixel budget, command stream byte budget, and 2048-byte error message truncation.
TEST(LuauRunner, SnapshotBudgetPlanBudgetAndErrorTruncation)
{
  ensureAppInitialized();
  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(8, 8, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();

  // Tight snapshot pixel budget (< 8*8=64)
  {
    LuauRequest req;
    req.source = "return";
    req.limits.maxImagePixels = 16;
    EXPECT_THROW((void)runLuauDrawingScript(sprite, req), std::runtime_error);
  }

  // Tight command stream budget
  {
    LuauRequest req;
    req.source = "app.activeImage:drawPixel(1, 1, Color(255, 0, 0, 255))";
    req.limits.maxPlanBytes = 4;
    EXPECT_THROW((void)runLuauDrawingScript(sprite, req), std::runtime_error);
  }

  // Error message longer than 2048 bytes is truncated to 2048 bytes
  {
    LuauRequest req;
    req.source = "error(string.rep('X', 3000))";
    try
    {
      (void)runLuauDrawingScript(sprite, req);
      FAIL() << "Expected script error";
    }
    catch (const std::runtime_error& e)
    {
      EXPECT_EQ(size_t(2048), std::string(e.what()).size());
    }
  }
}

// 8. Luau tilemap inspection & tile editing (Z opcode) + DocumentEngine::layers slices/tilesets metadata + undo.
TEST(LuauRunner, TilemapLayerReadWriteAndUndo)
{
  ensureAppInitialized();
  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(8, 8, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();

  auto ts = std::make_unique<doc::Tileset>();
  ts->id = 0;
  ts->name = "Terrain";
  ts->tileWidth = 4;
  ts->tileHeight = 4;
  auto emptyTile = ImageRef(Image::create(IMAGE_RGB, 4, 4));
  emptyTile->clear(0);
  auto redTile = ImageRef(Image::create(IMAGE_RGB, 4, 4));
  redTile->clear(rgba(220, 30, 40, 255));
  ts->tiles.push_back(emptyTile);
  ts->tiles.push_back(redTile);
  sprite->addTileset(std::move(ts));

  auto* tm = new doc::LayerTilemap(sprite, 0);
  tm->setName("Ground");
  sprite->folder()->addLayer(tm);

  doc::TilemapData td;
  td.width = 2;
  td.height = 2;
  td.tiles = {0, 0, 0, 0};
  auto cel = std::make_shared<Cel>(0, td.rasterize(sprite, tm->tileset()));
  cel->data()->setTilemapData(td);
  tm->addCel(cel);

  const std::string layersJson = DocumentEngine::layers(sprite, tm, 0);
  EXPECT_NE(std::string::npos, layersJson.find("\"kind\":\"tilemap\""));
  EXPECT_NE(std::string::npos, layersJson.find("\"tilesets\":[{\"id\":0,\"name\":\"Terrain\""));
  EXPECT_NE(std::string::npos, layersJson.find("\"slices\":[]"));

  LuauRequest req;
  req.source = R"LUAU(
    local s = app.activeSprite
    local tm = s.layers[2]
    assert(tm.isTilemap == true and tm.tilesetIndex == 0)
    local c = tm:cel(1)
    assert(c:getTile(1, 0) == 0)
    c:setTile(1, 0, 1)
    assert(c:getTile(1, 0) == 1)
  )LUAU";
  const LuauResult res = runLuauDrawingScript(sprite, req);
  EXPECT_NE(std::string::npos, res.plan.find("Z 1 0 1 0 1")) << res.plan;

  DocumentEngine engine(ctx);
  {
    std::istringstream apply("S1 1 script -1 -1 -1 -1 -1 -1 " + res.plan);
    engine.structure(apply, true);
  }
  EXPECT_EQ(1u, tm->cel(0)->data()->tilemapData()->getTile(1, 0));

  {
    std::istringstream undo("S1 2 undo 1 -1 -1 -1 -1 -1 ");
    engine.structure(undo, true);
  }
  EXPECT_EQ(0u, tm->cel(0)->data()->tilemapData()->getTile(1, 0));
}
