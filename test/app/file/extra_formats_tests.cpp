// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#include "tests.h"

#include "app/app.h"
#include "app/context.h"
#include "app/document.h"
#include "app/file/file.h"
#include "doc/cel.h"
#include "doc/image.h"
#include "doc/layer.h"
#include "doc/palette.h"
#include "doc/primitives.h"
#include "doc/sprite.h"
#include "doc/test_context.h"
#include "render/render.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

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

std::string makeTempPath(const std::string& name)
{
  auto dir = std::filesystem::temp_directory_path() / "besprited-extra-formats";
  std::filesystem::create_directories(dir);
  return (dir / name).string();
}

std::string readTextFile(const std::string& path)
{
  std::ifstream ifs(path);
  std::ostringstream ss;
  ss << ifs.rdbuf();
  return ss.str();
}

ImageRef renderFrame(const Sprite* sprite, frame_t frame)
{
  ImageRef out(Image::create(IMAGE_RGB, sprite->width(), sprite->height()));
  out->clear(0);
  render::Render().renderSprite(out.get(), sprite, frame);
  return out;
}
} // namespace

// 1. Multi-layer RGB PSD save & load: 8BPS header, PackBits RLE, layer names/opacity/visibility/pixels
TEST(ExtraFormats, MultiLayerRgbPsdRoundTripsLosslessly)
{
  ensureAppInitialized();
  const std::string path = makeTempPath("multilayer.psd");
  std::remove(path.c_str());

  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(16, 12, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();

  auto* sky = static_cast<LayerImage*>(sprite->layer(0));
  sky->setName("Sky");
  sky->setOpacity(255);
  clear_image(sky->cel(0)->image(), rgba(40, 120, 220, 255));

  auto* hero = new LayerImage(sprite);
  hero->setName("Hero");
  hero->setOpacity(200);
  ImageRef heroImg(Image::create(IMAGE_RGB, 6, 6));
  heroImg->clear(0);
  fill_rect(heroImg.get(), 1, 1, 4, 4, rgba(255, 60, 40, 255));
  put_pixel(heroImg.get(), 2, 2, rgba(255, 255, 80, 180));
  auto heroCel = std::make_shared<Cel>(0, heroImg);
  heroCel->setPosition(3, 2);
  hero->addCel(heroCel);
  sprite->folder()->addLayer(hero);

  auto* notes = new LayerImage(sprite);
  notes->setName("Notes");
  notes->setVisible(false);
  ImageRef notesImg(Image::create(IMAGE_RGB, 4, 4));
  clear_image(notesImg.get(), rgba(0, 255, 0, 255));
  notes->addCel(std::make_shared<Cel>(0, notesImg));
  sprite->folder()->addLayer(notes);

  ImageRef beforeComp = renderFrame(sprite, 0);
  doc->setFilename(path);
  ASSERT_EQ(0, app::save_document(&ctx, doc.get()));
  doc.close();

  // Check PSD binary signature ("8BPS")
  {
    std::ifstream f(path, std::ios::binary);
    char sig[4]{};
    f.read(sig, 4);
    EXPECT_EQ(std::string("8BPS", 4), std::string(sig, 4));
  }

  TestContextT<app::Context> rctx;
  ScopedDocument reloaded(app::load_document(&rctx, path.c_str(), false));
  ASSERT_NE(nullptr, reloaded);
  EXPECT_EQ(16, reloaded->sprite()->width());
  EXPECT_EQ(12, reloaded->sprite()->height());
  ASSERT_EQ(LayerIndex(3), reloaded->sprite()->countLayers());

  auto* rSky = static_cast<LayerImage*>(reloaded->sprite()->layer(0));
  auto* rHero = static_cast<LayerImage*>(reloaded->sprite()->layer(1));
  auto* rNotes = static_cast<LayerImage*>(reloaded->sprite()->layer(2));
  EXPECT_EQ("Sky", rSky->name());
  EXPECT_EQ("Hero", rHero->name());
  EXPECT_EQ(200, rHero->opacity());
  EXPECT_TRUE(rHero->isVisible());
  EXPECT_EQ("Notes", rNotes->name());
  EXPECT_FALSE(rNotes->isVisible());
  EXPECT_EQ(0, count_diff_between_images(beforeComp.get(), renderFrame(reloaded->sprite(), 0).get()));

  reloaded.close();
  std::remove(path.c_str());
}

// 2. Grayscale and Indexed PSD round-trips
TEST(ExtraFormats, GrayscaleAndIndexedPsdRoundTrip)
{
  ensureAppInitialized();

  // Grayscale PSD
  {
    const std::string path = makeTempPath("gray.psd");
    std::remove(path.c_str());
    TestContextT<app::Context> ctx;
    ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(8, 8, ColorMode::GRAYSCALE)));
    Sprite* sprite = doc->sprite();
    auto* layer = static_cast<LayerImage*>(sprite->layer(0));
    clear_image(layer->cel(0)->image(), graya(30, 255));
    fill_rect(layer->cel(0)->image(), 2, 2, 5, 5, graya(220, 255));
    ImageRef before = renderFrame(sprite, 0);

    doc->setFilename(path);
    ASSERT_EQ(0, app::save_document(&ctx, doc.get()));
    doc.close();

    TestContextT<app::Context> rctx;
    ScopedDocument reloaded(app::load_document(&rctx, path.c_str(), false));
    ASSERT_NE(nullptr, reloaded);
    EXPECT_EQ(IMAGE_GRAYSCALE, reloaded->sprite()->pixelFormat());
    EXPECT_EQ(0, count_diff_between_images(before.get(), renderFrame(reloaded->sprite(), 0).get()));
    reloaded.close();
    std::remove(path.c_str());
  }

  // Indexed PSD
  {
    const std::string path = makeTempPath("indexed.psd");
    std::remove(path.c_str());
    TestContextT<app::Context> ctx;
    ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(8, 8, ColorMode::INDEXED)));
    Sprite* sprite = doc->sprite();
    auto pal = Palette::create(4);
    pal->setEntry(0, rgba(10, 10, 10, 255));
    pal->setEntry(1, rgba(255, 0, 0, 255));
    pal->setEntry(2, rgba(0, 255, 0, 255));
    pal->setEntry(3, rgba(0, 0, 255, 255));
    sprite->setPalette(*pal, true);
    auto* layer = static_cast<LayerImage*>(sprite->layer(0));
    clear_image(layer->cel(0)->image(), 1);
    fill_rect(layer->cel(0)->image(), 2, 2, 5, 5, 2);
    put_pixel(layer->cel(0)->image(), 4, 4, 3);
    ImageRef before = renderFrame(sprite, 0);

    doc->setFilename(path);
    ASSERT_EQ(0, app::save_document(&ctx, doc.get()));
    doc.close();

    TestContextT<app::Context> rctx;
    ScopedDocument reloaded(app::load_document(&rctx, path.c_str(), false));
    ASSERT_NE(nullptr, reloaded);
    EXPECT_EQ(IMAGE_INDEXED, reloaded->sprite()->pixelFormat());
    EXPECT_EQ(0, count_diff_between_images(before.get(), renderFrame(reloaded->sprite(), 0).get()));
    reloaded.close();
    std::remove(path.c_str());
  }
}

// 3. SVG crisp pixel-art exporter merges horizontal runs, omits alpha=0, and writes valid viewBox SVG
TEST(ExtraFormats, SvgExporterMergesRunsAndSkipsTransparentPixels)
{
  ensureAppInitialized();
  const std::string path = makeTempPath("sprite.svg");
  std::remove(path.c_str());

  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(8, 4, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();
  auto* layer = static_cast<LayerImage*>(sprite->layer(0));
  Image* img = layer->cel(0)->image();
  img->clear(0);
  // 4 consecutive opaque red pixels on row 1 -> should merge into ONE rect of width="4"
  for (int x = 1; x <= 4; ++x)
    put_pixel(img, x, 1, rgba(255, 0, 0, 255));
  // 1 semi-transparent blue pixel at (6, 2)
  put_pixel(img, 6, 2, rgba(0, 0, 255, 128));

  doc->setFilename(path);
  ASSERT_EQ(0, app::save_document(&ctx, doc.get()));
  doc.close();

  const std::string svg = readTextFile(path);
  EXPECT_NE(std::string::npos, svg.find("<svg"));
  EXPECT_NE(std::string::npos, svg.find("viewBox=\"0 0 8 4\""));
  EXPECT_NE(std::string::npos, svg.find("shape-rendering=\"crispEdges\""));
  EXPECT_NE(std::string::npos, svg.find("<rect x=\"1\" y=\"1\" width=\"4\" height=\"1\" fill=\"#ff0000\""));
  EXPECT_NE(std::string::npos, svg.find("<rect x=\"6\" y=\"2\" width=\"1\" height=\"1\" fill=\"#0000ff\" fill-opacity="));
  // Count <rect occurrences: must be exactly 2 (transparent pixels skipped & 4 red pixels merged!)
  size_t rectCount = 0;
  for (size_t pos = 0; (pos = svg.find("<rect ", pos)) != std::string::npos; pos += 6)
    ++rectCount;
  EXPECT_EQ(2u, rectCount);

  std::remove(path.c_str());
}

// 4. CSS pixel-art box-shadow exporter emits exact coordinates & colors
TEST(ExtraFormats, CssExporterEmitsBoxShadowPixelArt)
{
  ensureAppInitialized();
  const std::string path = makeTempPath("sprite.css");
  std::remove(path.c_str());

  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(4, 4, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();
  auto* layer = static_cast<LayerImage*>(sprite->layer(0));
  Image* img = layer->cel(0)->image();
  img->clear(0);
  put_pixel(img, 1, 2, rgba(0x12, 0x34, 0x56, 255));
  put_pixel(img, 3, 0, rgba(0xff, 0x80, 0x00, 128));

  doc->setFilename(path);
  ASSERT_EQ(0, app::save_document(&ctx, doc.get()));
  doc.close();

  const std::string css = readTextFile(path);
  EXPECT_NE(std::string::npos, css.find("box-shadow:"));
  EXPECT_NE(std::string::npos, css.find("1px 2px #123456"));
  EXPECT_NE(std::string::npos, css.find("3px 0px rgba(255, 128, 0,"));

  std::remove(path.c_str());
}
