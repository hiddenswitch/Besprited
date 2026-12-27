// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#include "tests.h"

#include "app/app.h"
#include "app/commands/command.h"
#include "app/commands/commands.h"
#include "app/commands/params.h"
#include "app/context.h"
#include "app/document.h"
#include "app/document_undo.h"
#include "app/pref/preferences.h"
#include "app/tools/dynamics.h"
#include "doc/algorithm/skew_image.h"
#include "doc/cel.h"
#include "doc/dynamics.h"
#include "doc/image.h"
#include "doc/layer.h"
#include "doc/mask.h"
#include "doc/primitives.h"
#include "doc/sprite.h"
#include "doc/test_context.h"

#include <cmath>
#include <memory>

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
    if (!Preferences::hasInstance())
    {
      static auto* prefs = new app::Preferences();
      (void)prefs;
    }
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
  void close()
  {
    if (doc)
    {
      doc->close();
      doc.reset();
    }
  }
};
struct MutableSiteContext : public TestContextT<app::Context>
{
  Layer* activeLayer = nullptr;
  void setActiveLayer(Layer* l) { activeLayer = l; }
  void onGetActiveSite(Site* site) const override
  {
    TestContextT<app::Context>::onGetActiveSite(site);
    if (activeLayer)
      site->layer(activeLayer);
  }
};
} // namespace

// 1. Layer/Cel/Timeline/Preferences Ergonomics Commands
TEST(ErgonomicsAndDynamics, LayerSoloLockOpacityGroupAndPreferencesCommands)
{
  ensureAppInitialized();
  MutableSiteContext ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(16, 16, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();

  auto* l0 = static_cast<LayerImage*>(sprite->layer(0));
  auto* l1 = new LayerImage(sprite);
  l1->setName("Ink");
  auto* grp = new LayerFolder(sprite);
  grp->setName("FX");
  auto* l2 = new LayerImage(sprite);
  l2->setName("Glow");
  l2->setVisible(false); // Initially hidden
  grp->addLayer(l2);
  sprite->folder()->addLayer(l1);
  sprite->folder()->addLayer(grp);

  // SoloLayer on l1: hides l0 & grp, leaves l1 visible; second call restores exact prior visibility (l2 still hidden!)
  ctx.setActiveLayer(l1);
  app::Command* soloCmd = CommandsModule::instance()->getCommandByName(CommandId::SoloLayer);
  ASSERT_NE(nullptr, soloCmd);
  ctx.executeCommand(soloCmd);
  EXPECT_TRUE(l1->isVisible());
  EXPECT_FALSE(l0->isVisible());
  EXPECT_FALSE(grp->isVisible());

  ctx.executeCommand(soloCmd);
  EXPECT_TRUE(l0->isVisible());
  EXPECT_TRUE(l1->isVisible());
  EXPECT_TRUE(grp->isVisible());
  EXPECT_FALSE(l2->isVisible());

  // SoloLayer on folder keeps folder + children visible, then restores
  ctx.setActiveLayer(grp);
  ctx.executeCommand(soloCmd);
  EXPECT_TRUE(grp->isVisible());
  EXPECT_TRUE(l2->isVisible());
  EXPECT_FALSE(l0->isVisible());
  ctx.executeCommand(soloCmd);
  EXPECT_FALSE(l2->isVisible());

  // LayerLock toggles editable + isChecked
  ctx.setActiveLayer(l1);
  app::Command* lockCmd = CommandsModule::instance()->getCommandByName(CommandId::LayerLock);
  ASSERT_NE(nullptr, lockCmd);
  EXPECT_FALSE(lockCmd->isChecked(&ctx));
  EXPECT_TRUE(l1->isEditable());
  ctx.executeCommand(lockCmd);
  EXPECT_TRUE(lockCmd->isChecked(&ctx));
  EXPECT_FALSE(l1->isEditable());
  ctx.executeCommand(lockCmd);
  EXPECT_FALSE(lockCmd->isChecked(&ctx));
  EXPECT_TRUE(l1->isEditable());

  // LayerOpacity & CelOpacity (with undo/redo)
  auto cel1 = std::make_shared<Cel>(0, ImageRef(Image::create(IMAGE_RGB, 16, 16)));
  cel1->image()->clear(0);
  l1->addCel(cel1);

  app::Command* layerOpCmd = CommandsModule::instance()->getCommandByName(CommandId::LayerOpacity);
  app::Command* celOpCmd = CommandsModule::instance()->getCommandByName(CommandId::CelOpacity);
  ASSERT_NE(nullptr, layerOpCmd);
  ASSERT_NE(nullptr, celOpCmd);

  Params pLo;
  pLo.set("opacity", "140");
  ctx.executeCommand(layerOpCmd, pLo);
  EXPECT_EQ(140, l1->opacity());
  doc->undoHistory()->undo();
  EXPECT_EQ(255, l1->opacity());
  doc->undoHistory()->redo();
  EXPECT_EQ(140, l1->opacity());

  Params pCo;
  pCo.set("opacity", "100");
  ctx.executeCommand(celOpCmd, pCo);
  EXPECT_EQ(100, cel1->opacity());
  doc->undoHistory()->undo();
  EXPECT_EQ(255, cel1->opacity());

  // ToggleOtherLayersOpacity dims non-active image layers and restores on second call
  app::Command* otherOpCmd = CommandsModule::instance()->getCommandByName(CommandId::ToggleOtherLayersOpacity);
  ASSERT_NE(nullptr, otherOpCmd);
  l0->setOpacity(240);
  ctx.setActiveLayer(l1);
  ctx.executeCommand(otherOpCmd);
  EXPECT_EQ(140, l1->opacity());
  EXPECT_LT(l0->opacity(), 240);
  ctx.executeCommand(otherOpCmd);
  EXPECT_EQ(240, l0->opacity());

  // OpenGroup toggles collapsed state on a folder
  ctx.setActiveLayer(grp);
  app::Command* openGroupCmd = CommandsModule::instance()->getCommandByName(CommandId::OpenGroup);
  ASSERT_NE(nullptr, openGroupCmd);
  const bool wasCollapsed = grp->isCollapsed();
  ctx.executeCommand(openGroupCmd);
  EXPECT_NE(wasCollapsed, grp->isCollapsed());
  ctx.executeCommand(openGroupCmd);
  EXPECT_EQ(wasCollapsed, grp->isCollapsed());

  // SwapCheckerboardColors, SetPlaybackSpeed, ToggleTimelineThumbnails, ContiguousFill
  auto& pref = Preferences::instance();
  auto& docPref = pref.document(doc.get());
  const app::Color c1Before = docPref.bg.color1();
  const app::Color c2Before = docPref.bg.color2();
  app::Command* swapBgCmd = CommandsModule::instance()->getCommandByName(CommandId::SwapCheckerboardColors);
  ASSERT_NE(nullptr, swapBgCmd);
  ctx.executeCommand(swapBgCmd);
  EXPECT_EQ(c2Before, docPref.bg.color1());
  EXPECT_EQ(c1Before, docPref.bg.color2());

  app::Command* speedCmd = CommandsModule::instance()->getCommandByName(CommandId::SetPlaybackSpeed);
  ASSERT_NE(nullptr, speedCmd);
  Params pSpeed;
  pSpeed.set("multiplier", "2.0");
  ctx.executeCommand(speedCmd, pSpeed);
  EXPECT_NEAR(2.0, pref.general.playbackSpeed(), 1e-6);

  app::Command* thumbsCmd = CommandsModule::instance()->getCommandByName(CommandId::ToggleTimelineThumbnails);
  ASSERT_NE(nullptr, thumbsCmd);
  const bool thumbsBefore = pref.general.timelineThumbnails();
  ctx.executeCommand(thumbsCmd);
  EXPECT_NE(thumbsBefore, pref.general.timelineThumbnails());

  app::Command* contigCmd = CommandsModule::instance()->getCommandByName(CommandId::ContiguousFill);
  ASSERT_NE(nullptr, contigCmd);
  const bool contigBefore = contigCmd->isChecked(&ctx);
  ctx.executeCommand(contigCmd);
  EXPECT_NE(contigBefore, contigCmd->isChecked(&ctx));

  doc.close();
}

// 2. FillAndStroke command fills interior and strokes border of mask in one undoable transaction
TEST(ErgonomicsAndDynamics, FillAndStrokePaintsInteriorAndBorderUndoably)
{
  ensureAppInitialized();
  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(12, 12, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();
  auto* layer = static_cast<LayerImage*>(sprite->layer(0));
  layer->cel(0)->image()->clear(0);

  Mask mask;
  mask.replace(gfx::Rect(2, 2, 6, 6));
  doc->setMask(&mask);
  doc->setMaskVisible(true);

  app::Command* fsCmd = CommandsModule::instance()->getCommandByName(CommandId::FillAndStroke);
  ASSERT_NE(nullptr, fsCmd);
  Params p;
  p.set("fillColor", "rgb{10,200,40}");
  p.set("strokeColor", "rgb{250,20,30}");
  ctx.executeCommand(fsCmd, p);

  auto pixelAtSprite = [&](int x, int y) -> color_t
  {
    auto cel = layer->cel(0);
    if (!cel || !cel->image())
      return 0u;
    const int lx = x - cel->x();
    const int ly = y - cel->y();
    if (lx < 0 || ly < 0 || lx >= cel->image()->width() || ly >= cel->image()->height())
      return 0u;
    return get_pixel(cel->image(), lx, ly);
  };
  const color_t fillC = rgba(10, 200, 40, 255);
  const color_t strokeC = rgba(250, 20, 30, 255);
  EXPECT_EQ(strokeC, pixelAtSprite(2, 2)); // border
  EXPECT_EQ(strokeC, pixelAtSprite(7, 7)); // border
  EXPECT_EQ(fillC, pixelAtSprite(4, 4));   // interior
  EXPECT_EQ(0u, pixelAtSprite(0, 0));      // outside

  doc->undoHistory()->undo();
  EXPECT_EQ(0u, pixelAtSprite(4, 4));
  EXPECT_EQ(0u, pixelAtSprite(2, 2));

  doc.close();
}

// 3. Brush Dynamics (Pressure + Velocity -> Size, Angle, Gradient interpolation & clamping)
TEST(ErgonomicsAndDynamics, BrushDynamicsEvaluatesPressureAndVelocity)
{
  doc::DynamicsOptions opts;
  opts.size = doc::DynamicSensor::Pressure;
  opts.angle = doc::DynamicSensor::Velocity;
  opts.gradient = doc::DynamicSensor::Pressure;
  opts.minSize = 2;
  opts.maxSize = 18;
  opts.minAngle = -90;
  opts.maxAngle = 90;
  opts.minVelocity = 0.0;
  opts.maxVelocity = 100.0;

  // Low pressure (0.0), zero velocity
  auto s0 = app::tools::evaluateDynamics(opts, 0.0, 0.0);
  EXPECT_EQ(2, s0.size);
  EXPECT_EQ(-90, s0.angle);
  EXPECT_NEAR(0.0, s0.gradient, 1e-6);

  // Mid pressure (0.5), mid velocity (50.0)
  auto sMid = app::tools::evaluateDynamics(opts, 0.5, 50.0);
  EXPECT_EQ(10, sMid.size);
  EXPECT_EQ(0, sMid.angle);
  EXPECT_NEAR(0.5, sMid.gradient, 1e-6);

  // Over-clamped inputs (pressure 1.8, velocity 500.0)
  auto sHi = app::tools::evaluateDynamics(opts, 1.8, 500.0);
  EXPECT_EQ(18, sHi.size);
  EXPECT_EQ(90, sHi.angle);
  EXPECT_NEAR(1.0, sHi.gradient, 1e-6);

  // Static mode keeps base maxSize/0 angle/0 gradient + degenerate range safety
  opts.size = doc::DynamicSensor::Static;
  opts.angle = doc::DynamicSensor::Static;
  opts.gradient = doc::DynamicSensor::Static;
  auto sStatic = app::tools::evaluateDynamics(opts, 0.1, 10.0);
  EXPECT_EQ(18, sStatic.size);
  EXPECT_EQ(0, sStatic.angle);
  EXPECT_NEAR(0.0, sStatic.gradient, 1e-6);
  opts.gradient = doc::DynamicSensor::Velocity;
  opts.minVelocity = 50.0;
  opts.maxVelocity = 50.0;
  EXPECT_NEAR(0.0, app::tools::evaluateDynamics(opts, 0.5, 50.0).gradient, 1e-6);
}

// 4. Selection / Image Skew (Horizontal & Vertical Shear) + Skew command with undo/redo
TEST(ErgonomicsAndDynamics, SkewImageAndCommandApplyUndoableShear)
{
  ensureAppInitialized();
  // Pure algorithm check: 4x4 vertical line at x=1 sheared horizontally by 45 degrees (tan(45)=1)
  ImageRef src(Image::create(IMAGE_RGB, 4, 4));
  src->clear(0);
  const color_t white = rgba(255, 255, 255, 255);
  for (int y = 0; y < 4; ++y)
    put_pixel(src.get(), 1, y, white);

  ImageRef sheared = doc::algorithm::skew_image(src.get(), 45.0, 0.0);
  ASSERT_NE(nullptr, sheared.get());
  EXPECT_GT(sheared->width(), src->width());
  EXPECT_EQ(src->height(), sheared->height());
  // Row 0 and Row 3 should now be horizontally offset by 3 pixels!
  int xRow0 = -1, xRow3 = -1;
  for (int x = 0; x < sheared->width(); ++x)
  {
    if (get_pixel(sheared.get(), x, 0) == white)
      xRow0 = x;
    if (get_pixel(sheared.get(), x, 3) == white)
      xRow3 = x;
  }
  ASSERT_GE(xRow0, 0);
  ASSERT_GE(xRow3, 0);
  EXPECT_EQ(3, std::abs(xRow3 - xRow0));

  // Registered Skew command on document with undo/redo
  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(16, 16, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();
  auto* layer = static_cast<LayerImage*>(sprite->layer(0));
  Image* img = layer->cel(0)->image();
  img->clear(0);
  for (int y = 4; y < 8; ++y)
    put_pixel(img, 6, y, white);
  ImageRef before(Image::createCopy(img));

  app::Command* skewCmd = CommandsModule::instance()->getCommandByName(CommandId::Skew);
  ASSERT_NE(nullptr, skewCmd);
  Params pSkew;
  pSkew.set("skewX", "45");
  pSkew.set("skewY", "0");
  ctx.executeCommand(skewCmd, pSkew);

  EXPECT_GT(count_diff_between_images(before.get(), layer->cel(0)->image()), 0);
  doc->undoHistory()->undo();
  EXPECT_EQ(0, count_diff_between_images(before.get(), layer->cel(0)->image()));

  doc.close();
}
