// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#include "tests.h"

#include "app/app.h"
#include "app/cmd/set_cel_zindex.h"
#include "app/commands/command.h"
#include "app/commands/commands.h"
#include "app/commands/params.h"
#include "app/context.h"
#include "app/document.h"
#include "app/document_exporter.h"
#include "app/file/file.h"
#include "app/pref/preferences.h"
#include "app/tools/dynamics.h"
#include "app/tools/gradient.h"
#include "app/transaction.h"
#include "doc/cel.h"
#include "doc/color_management.h"
#include "doc/color_space.h"
#include "doc/frame_tag.h"
#include "doc/image.h"
#include "doc/layer.h"
#include "doc/layer_tilemap.h"
#include "doc/mask.h"
#include "doc/palette.h"
#include "doc/primitives.h"
#include "doc/sprite.h"
#include "doc/test_context.h"
#include "doc/tileset.h"
#include "render/render.h"

#include <cmath>
#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>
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
  app::Document* operator->() const { return doc.get(); }
  app::Document* get() const { return doc.get(); }
};
} // namespace

// 1. ICC RGB Matrix-TRC parsing, Bradford D50->D65 + sRGB display transform, and Render integration.
TEST(AsepriteParityAndUI, IccColorManagementTransformAndRenderDisplayPipeline)
{
  ensureAppInitialized();

  // Display P3 primaries (D50 PCS adapted) with gamma 2.2
  const auto p3Icc = buildMatrixIccProfile({0.51512, 0.24120, -0.00105}, {0.29198, 0.69225, 0.04189},
                                           {0.15710, 0.06657, 0.78407}, 2.2);
  ASSERT_GT(p3Icc.size(), 150u);

  const ColorSpace p3 = ColorSpace::MakeICC(p3Icc);
  const ColorTransform xf = ColorTransform::createToSRGB(p3);
  EXPECT_FALSE(xf.isIdentity());

  // Transparent pixel stays transparent; pure green in P3 maps into sRGB differently from identity.
  EXPECT_EQ(rgba(0, 0, 0, 0), xf.convertRgba(rgba(0, 0, 0, 0)));
  const color_t p3Red = rgba(200, 50, 40, 255);
  const color_t srgbRed = xf.convertRgba(p3Red);
  EXPECT_EQ(255, rgba_geta(srgbRed));
  EXPECT_GT(rgba_getr(srgbRed), rgba_getr(p3Red)); // Wide-gamut P3 red boosts sRGB R!

  // Custom sRGB gamma 1.8 also produces a non-identity transform
  const ColorTransform g18 = ColorTransform::createToSRGB(ColorSpace::MakeSRGB(1.8));
  EXPECT_FALSE(g18.isIdentity());
  EXPECT_GT(rgba_getr(g18.convertRgba(rgba(128, 128, 128, 255))), 128);

  // None / invalid ICC gracefully stays identity
  EXPECT_TRUE(ColorTransform::createToSRGB(ColorSpace::MakeNone()).isIdentity());
  EXPECT_TRUE(ColorTransform::createToSRGB(ColorSpace::MakeICC({1, 2, 3})).isIdentity());

  // Render::setColorManagementEnabled(true) applies ICC display transform on RGB output
  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(4, 4, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();
  sprite->setColorSpace(p3);
  sprite->layer(0)->cel(0)->image()->clear(p3Red);

  std::unique_ptr<Image> rawOut(Image::create(IMAGE_RGB, 4, 4));
  std::unique_ptr<Image> cmOut(Image::create(IMAGE_RGB, 4, 4));
  render::Render r1;
  r1.renderSprite(rawOut.get(), sprite, 0);
  render::Render r2;
  r2.setColorManagementEnabled(true);
  r2.renderSprite(cmOut.get(), sprite, 0);
  EXPECT_EQ(p3Red, get_pixel(rawOut.get(), 2, 2));
  EXPECT_EQ(srgbRed, get_pixel(cmOut.get(), 2, 2));
}

// 2. Reference layers (0x2004 bit 64), CelExtra preciseBounds (0x2006), Cel zIndex (0x2005),
//    undoable commands, Aseprite round-trip, and z-sorted + preciseBounds rendering.
TEST(AsepriteParityAndUI, ReferenceLayerPreciseBoundsAndCelZIndexRoundTripAndRender)
{
  ensureAppInitialized();
  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(8, 8, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();

  auto* bottom = static_cast<LayerImage*>(sprite->layer(0));
  bottom->setName("Bottom");
  bottom->cel(0)->image()->clear(0);
  put_pixel(bottom->cel(0)->image(), 2, 2, rgba(240, 20, 20, 255));

  auto* top = new LayerImage(sprite);
  top->setName("Top");
  auto topImg = ImageRef(Image::create(IMAGE_RGB, 8, 8));
  topImg->clear(0);
  put_pixel(topImg.get(), 2, 2, rgba(20, 40, 240, 255));
  top->addCel(std::make_shared<Cel>(0, topImg));
  sprite->folder()->addLayer(top);

  // Default order: Top (blue) covers Bottom (red)
  std::unique_ptr<Image> out(Image::create(IMAGE_RGB, 8, 8));
  render::Render r;
  r.renderSprite(out.get(), sprite, 0);
  EXPECT_EQ(rgba(20, 40, 240, 255), get_pixel(out.get(), 2, 2));

  // Raise Bottom cel zIndex to +2 -> Bottom (red) now renders ABOVE Top (blue)!
  {
    Transaction tx(&ctx, "ZIndex", ModifyDocument);
    tx.execute(new cmd::SetCelZIndex(bottom->cel(0), 2));
    tx.commit();
  }
  EXPECT_EQ(2, bottom->cel(0)->zIndex());
  r.renderSprite(out.get(), sprite, 0);
  EXPECT_EQ(rgba(240, 20, 20, 255), get_pixel(out.get(), 2, 2));

  // Reference layer with floating preciseBounds (0x2006 CelExtra)
  auto* refLayer = new LayerImage(sprite);
  refLayer->setName("Ref");
  auto refImg = ImageRef(Image::create(IMAGE_RGB, 2, 2));
  refImg->clear(rgba(30, 220, 90, 255));
  auto refCel = std::make_shared<Cel>(0, refImg);
  refLayer->addCel(refCel);
  sprite->folder()->addLayer(refLayer);

  {
    Transaction tx(&ctx, "RefLayer", ModifyDocument);
    tx.execute(new cmd::SetLayerReference(refLayer, true));
    tx.execute(new cmd::SetCelPreciseBounds(refCel, gfx::RectF(1.5, 1.5, 4.0, 4.0)));
    tx.commit();
  }
  EXPECT_TRUE(refLayer->isReference());
  ASSERT_TRUE(refCel->data()->hasPreciseBounds());

  // Render at 2x zoom:
  // - At (4, 4) (sprite 2,2): Bottom (order 0, zIndex +2 -> eff 2, tie-break +2) still beats Ref (order 2, zIndex 0)!
  // - At (6, 6) (sprite 3,3): Bottom is transparent, so Ref's preciseBounds [1.5..5.5) -> zoomed [3..11) is green!
  std::unique_ptr<Image> zoomed(Image::create(IMAGE_RGB, 16, 16));
  r.renderSprite(zoomed.get(), sprite, 0, gfx::Clip(0, 0, 0, 0, 16, 16), render::Zoom(2, 1));
  EXPECT_EQ(rgba(240, 20, 20, 255), get_pixel(zoomed.get(), 4, 4));
  EXPECT_EQ(rgba(30, 220, 90, 255), get_pixel(zoomed.get(), 6, 6));

  // Save to .aseprite & reload: verify zIndex, Reference flag, and 0x2006 preciseBounds round-trip!
  const std::string path = "/tmp/besprited_ref_zindex_test.aseprite";
  doc->setFilename(path);
  ASSERT_EQ(0, app::save_document(&ctx, doc.get()));

  TestContextT<app::Context> ctx2;
  ScopedDocument reloaded(app::load_document(&ctx2, path.c_str(), true));
  ASSERT_NE(nullptr, reloaded.get());
  EXPECT_EQ(2, reloaded->sprite()->layer(0)->cel(0)->zIndex());
  const Layer* reloadedRef = reloaded->sprite()->indexToLayer(LayerIndex(2));
  ASSERT_NE(nullptr, reloadedRef);
  EXPECT_TRUE(reloadedRef->isReference());
  ASSERT_TRUE(reloadedRef->cel(0)->data()->hasPreciseBounds());
  const gfx::RectF pb = *reloadedRef->cel(0)->data()->preciseBounds();
  EXPECT_NEAR(1.5, pb.x, 1e-3);
  EXPECT_NEAR(1.5, pb.y, 1e-3);
  EXPECT_NEAR(4.0, pb.w, 1e-3);
  EXPECT_NEAR(4.0, pb.h, 1e-3);

  std::remove(path.c_str());
}

// 3. Gradient tool with Linear/Radial modes and Ordered Bayer Dithering (2x2, 4x4, 8x8, Smooth) + undoable command.
TEST(AsepriteParityAndUI, GradientToolLinearRadialBayerDitheringAndCommands)
{
  ensureAppInitialized();

  // Bayer thresholds lie strictly in (0, 1) even for negative coordinates
  for (auto m : {tools::DitherMatrix::Bayer2x2, tools::DitherMatrix::Bayer4x4, tools::DitherMatrix::Bayer8x8})
  {
    for (int y = -4; y < 8; ++y)
      for (int x = -4; x < 8; ++x)
      {
        const double th = tools::bayerThreshold(x, y, m);
        EXPECT_GT(th, 0.0);
        EXPECT_LT(th, 1.0);
      }
  }

  // RGB Linear Bayer4x4 gradient + Radial Smooth gradient + Mask clipping + Grayscale + Indexed
  std::unique_ptr<Image> rgb(Image::create(IMAGE_RGB, 16, 8));
  rgb->clear(0);
  tools::GradientOptions opts;
  opts.start = gfx::Point(0, 0);
  opts.end = gfx::Point(15, 0);
  opts.type = tools::GradientType::Linear;
  opts.dither = tools::DitherMatrix::Bayer4x4;
  const color_t fg = rgba(255, 0, 0, 255);
  const color_t bg = rgba(0, 0, 255, 255);
  tools::renderGradient(rgb.get(), rgb->bounds(), nullptr, nullptr, fg, bg, opts);
  EXPECT_EQ(fg, get_pixel(rgb.get(), 0, 0));
  EXPECT_EQ(bg, get_pixel(rgb.get(), 15, 0));
  // Midpoint contains both fg and bg pixels due to Bayer4x4 ordered dithering
  int fgMid = 0, bgMid = 0;
  for (int y = 0; y < 8; ++y)
  {
    const color_t p = get_pixel(rgb.get(), 8, y);
    if (p == fg)
      ++fgMid;
    else if (p == bg)
      ++bgMid;
  }
  EXPECT_GT(fgMid, 0);
  EXPECT_GT(bgMid, 0);

  // Radial smooth gradient with mask & opacity
  opts.type = tools::GradientType::Radial;
  opts.dither = tools::DitherMatrix::None;
  opts.start = gfx::Point(8, 4);
  opts.end = gfx::Point(15, 4);
  opts.opacity = 180;
  Mask mask;
  mask.replace(gfx::Rect(4, 2, 8, 4));
  tools::renderGradient(rgb.get(), rgb->bounds(), &mask, nullptr, fg, bg, opts);
  EXPECT_EQ(fg, get_pixel(rgb.get(), 0, 0)); // Outside mask unchanged

  // Indexed & Grayscale smooth gradients
  std::unique_ptr<Image> gray(Image::create(IMAGE_GRAYSCALE, 8, 4));
  gray->clear(0);
  opts.type = tools::GradientType::Linear;
  opts.start = gfx::Point(0, 0);
  opts.end = gfx::Point(7, 0);
  opts.opacity = 255;
  tools::renderGradient(gray.get(), gray->bounds(), nullptr, nullptr, graya(20, 255), graya(220, 255), opts);
  EXPECT_LT(graya_getv(get_pixel(gray.get(), 1, 0)), graya_getv(get_pixel(gray.get(), 6, 0)));

  auto pal = Palette::create(4);
  pal->setEntry(0, rgba(0, 0, 0, 0));
  pal->setEntry(1, rgba(0, 0, 0, 255));
  pal->setEntry(2, rgba(128, 128, 128, 255));
  pal->setEntry(3, rgba(255, 255, 255, 255));
  std::unique_ptr<Image> idx(Image::create(IMAGE_INDEXED, 8, 4));
  idx->clear(0);
  tools::renderGradient(idx.get(), idx->bounds(), nullptr, pal.get(), 1, 3, opts);
  EXPECT_EQ(1u, get_pixel(idx.get(), 0, 0));
  EXPECT_EQ(3u, get_pixel(idx.get(), 7, 0));

  // Execute undoable Gradient, SetCelZIndex, ToggleLayerReference commands through CommandFactory!
  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(8, 8, ColorMode::RGB)));
  auto* cmdGrad = CommandsModule::instance()->getCommandByName(CommandId::Gradient);
  ASSERT_NE(nullptr, cmdGrad);
  Params gp;
  gp.set("x0", "0");
  gp.set("y0", "0");
  gp.set("x1", "7");
  gp.set("y1", "0");
  gp.set("type", "linear");
  gp.set("dither", "bayer2x2");
  ctx.executeCommand(cmdGrad, gp);

  auto* cmdZ = CommandsModule::instance()->getCommandByName(CommandId::SetCelZIndex);
  ASSERT_NE(nullptr, cmdZ);
  Params zp;
  zp.set("delta", "3");
  ctx.executeCommand(cmdZ, zp);
  EXPECT_EQ(3, doc->sprite()->layer(0)->cel(0)->zIndex());

  auto* cmdRef = CommandsModule::instance()->getCommandByName(CommandId::ToggleLayerReference);
  ASSERT_NE(nullptr, cmdRef);
  ctx.executeCommand(cmdRef);
  EXPECT_TRUE(doc->sprite()->layer(0)->isReference());

  // Dynamics active options sanity check
  auto& dyn = tools::activeDynamicsOptions();
  dyn.size = doc::DynamicSensor::Pressure;
  dyn.minSize = 1;
  dyn.maxSize = 10;
  const auto st = tools::evaluateDynamics(dyn, 0.5, 0.0);
  EXPECT_GE(st.size, 5);
  EXPECT_LE(st.size, 6);
  dyn = doc::DynamicsOptions{};
}

// 4. Aseprite 1.3 DocumentExporter JSON metadata: meta.slices (9-patch/pivot), meta.frameTags (repeat), meta.layers.
TEST(AsepriteParityAndUI, DocumentExporterEmitsAseprite13JsonWithSlicesTagsAndLayers)
{
  ensureAppInitialized();
  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(8, 8, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();
  sprite->layer(0)->setName("Hero");
  put_pixel(sprite->layer(0)->cel(0)->image(), 1, 1, rgba(255, 80, 40, 255));
  sprite->addFrame(1);

  auto* tag = new FrameTag(0, 1);
  tag->setName("Idle");
  tag->setRepeat(4);
  sprite->frameTags().add(tag);

  doc::Slice sl;
  sl.name = "Hitbox";
  sl.flags = 3u;
  doc::SliceKey key{};
  key.frame = 0;
  key.x = 1;
  key.y = 2;
  key.width = 6;
  key.height = 5;
  key.center = {1, 1, 4, 3};
  key.pivot = {3, 2};
  sl.keys.push_back(key);
  sprite->slices().push_back(sl);

  const std::string pngPath = "/tmp/besprited_sheet_test.png";
  const std::string jsonPath = "/tmp/besprited_sheet_test.json";
  DocumentExporter exporter;
  exporter.setSpriteSheetType(SpriteSheetType::Packed);
  exporter.setDataFormat(DocumentExporter::JsonArrayDataFormat);
  exporter.setTextureFilename(pngPath);
  exporter.setDataFilename(jsonPath);
  exporter.setListLayers(true);
  exporter.setListFrameTags(true);
  exporter.setListSlices(true);
  exporter.addDocument(doc.get());
  std::unique_ptr<app::Document> sheet(exporter.exportSheet());
  ASSERT_NE(nullptr, sheet);
  sheet->close();

  std::ifstream ifs(jsonPath);
  std::string json((std::istreambuf_iterator<char>(ifs)), std::istreambuf_iterator<char>());
  EXPECT_NE(std::string::npos, json.find("\"frameTags\"")) << json;
  EXPECT_NE(std::string::npos, json.find("\"repeat\": \"4\"")) << json;
  EXPECT_NE(std::string::npos, json.find("\"layers\"")) << json;
  EXPECT_NE(std::string::npos, json.find("\"slices\"")) << json;
  EXPECT_NE(std::string::npos, json.find("\"Hitbox\"")) << json;
  EXPECT_NE(std::string::npos, json.find("\"center\"")) << json;
  EXPECT_NE(std::string::npos, json.find("\"pivot\"")) << json;

  std::remove(pngPath.c_str());
  std::remove(jsonPath.c_str());
}
