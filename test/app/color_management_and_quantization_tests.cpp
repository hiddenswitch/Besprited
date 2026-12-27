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
#include "doc/color_space.h"
#include "doc/image.h"
#include "doc/layer.h"
#include "doc/octree_map.h"
#include "doc/palette.h"
#include "doc/pixel_ratio.h"
#include "doc/primitives.h"
#include "doc/sprite.h"
#include "doc/test_context.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <memory>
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
  auto dir = std::filesystem::temp_directory_path() / "besprited-color-mgmt";
  std::filesystem::create_directories(dir);
  return (dir / name).string();
}
} // namespace

// 1. ColorSpace sRGB <-> Linear math + Sprite::colorSpace() (sRGB + gamma & ICC) + PixelRatio round-trip in .aseprite
TEST(ColorManagementAndQuantization, ColorSpaceAndPixelRatioRoundTripInAseprite)
{
  ensureAppInitialized();

  // sRGB <-> Linear transfer curve accuracy across full 8-bit ramp
  for (int v = 0; v <= 255; ++v)
  {
    const double s = v / 255.0;
    const double lin = doc::srgbToLinear(s);
    const double back = doc::linearToSrgb(lin);
    EXPECT_NEAR(s, back, 1e-6) << "v=" << v;
  }
  EXPECT_NEAR(0.214041, doc::srgbToLinear(0.5), 1e-4);

  // Test 1A: sRGB with custom gamma (2.2) + 2:1 PixelRatio
  {
    const std::string path = makeTempPath("srgb-pixel-ratio.aseprite");
    std::remove(path.c_str());

    TestContextT<app::Context> ctx;
    ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(16, 8, ColorMode::RGB)));
    Sprite* sprite = doc->sprite();
    sprite->setColorSpace(doc::ColorSpace::MakeSRGB(2.2));
    sprite->setPixelRatio(doc::PixelRatio(2, 1));
    doc->setFilename(path);
    ASSERT_EQ(0, app::save_document(&ctx, doc.get()));
    doc.close();

    TestContextT<app::Context> rctx;
    ScopedDocument reloaded(app::load_document(&rctx, path.c_str(), true));
    ASSERT_NE(nullptr, reloaded);
    EXPECT_EQ(doc::ColorSpace::SRGB, reloaded->sprite()->colorSpace().type());
    EXPECT_TRUE(reloaded->sprite()->colorSpace().hasGamma());
    EXPECT_NEAR(2.2, reloaded->sprite()->colorSpace().gamma(), 1e-3);
    EXPECT_EQ(2, reloaded->sprite()->pixelRatio().w);
    EXPECT_EQ(1, reloaded->sprite()->pixelRatio().h);
    reloaded.close();
    std::remove(path.c_str());
  }

  // Test 1B: Embedded ICC profile + 1:2 PixelRatio
  {
    const std::string path = makeTempPath("icc-pixel-ratio.aseprite");
    std::remove(path.c_str());

    const std::vector<uint8_t> fakeIcc = {'I', 'C', 'C', '_', 'P', 'R', 'O', 'F', 0x01, 0x02, 0x03, 0x04};
    TestContextT<app::Context> ctx;
    ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(8, 16, ColorMode::RGB)));
    Sprite* sprite = doc->sprite();
    sprite->setColorSpace(doc::ColorSpace::MakeICC(fakeIcc));
    sprite->setPixelRatio(doc::PixelRatio(1, 2));
    doc->setFilename(path);
    ASSERT_EQ(0, app::save_document(&ctx, doc.get()));
    doc.close();

    TestContextT<app::Context> rctx;
    ScopedDocument reloaded(app::load_document(&rctx, path.c_str(), true));
    ASSERT_NE(nullptr, reloaded);
    EXPECT_EQ(doc::ColorSpace::ICC, reloaded->sprite()->colorSpace().type());
    EXPECT_EQ(fakeIcc, reloaded->sprite()->colorSpace().iccData());
    EXPECT_EQ(1, reloaded->sprite()->pixelRatio().w);
    EXPECT_EQ(2, reloaded->sprite()->pixelRatio().h);
    reloaded.close();
    std::remove(path.c_str());
  }
}

// 2. OctreeMap quantizes rich multi-color RGB image to <= N palette colors & performs fast accurate lookup
TEST(ColorManagementAndQuantization, OctreeMapQuantizesAndMapsColorsAccurately)
{
  // Create a 64x64 image with 4 distinct color clusters (reds, greens, blues, yellows) + subtle gradient noise
  ImageRef img(Image::create(IMAGE_RGB, 64, 64));
  for (int y = 0; y < 64; ++y)
  {
    for (int x = 0; x < 64; ++x)
    {
      int r = 0, g = 0, b = 0;
      if (x < 32 && y < 32)
      {
        r = 220 + (x % 32);
        g = 20 + (y % 20);
        b = 15 + ((x + y) % 16);
      }
      else if (x >= 32 && y < 32)
      {
        r = 15 + (x % 16);
        g = 210 + (y % 32);
        b = 25 + ((x + y) % 20);
      }
      else if (x < 32 && y >= 32)
      {
        r = 20 + (x % 16);
        g = 30 + (y % 20);
        b = 215 + ((x + y) % 32);
      }
      else
      {
        r = 230 + (x % 20);
        g = 220 + (y % 25);
        b = 20 + ((x + y) % 16);
      }
      put_pixel(img.get(), x, y, rgba(r, g, b, 255));
    }
  }

  doc::OctreeMap octree;
  octree.feedImage(img.get());
  auto pal = doc::Palette::create(16);
  octree.makePalette(pal.get(), 16, 0);
  ASSERT_LE(pal->size(), 16);
  ASSERT_GE(pal->size(), 4);

  // Map every pixel back through octree.mapColor and verify low RMS RGB error (< 12 per channel!)
  double sumSqErr = 0.0;
  const int total = 64 * 64;
  for (int y = 0; y < 64; ++y)
  {
    for (int x = 0; x < 64; ++x)
    {
      const color_t src = get_pixel(img.get(), x, y);
      const int idx = octree.mapColor(rgba_getr(src), rgba_getg(src), rgba_getb(src), rgba_geta(src));
      ASSERT_GE(idx, 0);
      ASSERT_LT(idx, pal->size());
      const color_t mapped = pal->entry(idx);
      const double dr = double(rgba_getr(src)) - double(rgba_getr(mapped));
      const double dg = double(rgba_getg(src)) - double(rgba_getg(mapped));
      const double db = double(rgba_getb(src)) - double(rgba_getb(mapped));
      sumSqErr += (dr * dr + dg * dg + db * db) / 3.0;
    }
  }
  const double rms = std::sqrt(sumSqErr / total);
  EXPECT_LT(rms, 12.0) << "Octree quantization RMS error too high: " << rms;

  // Also test feeding an explicit palette (regenerateMap) -> exact color matches!
  auto fixedPal = doc::Palette::create(4);
  fixedPal->setEntry(0, rgba(0, 0, 0, 0));
  fixedPal->setEntry(1, rgba(255, 0, 0, 255));
  fixedPal->setEntry(2, rgba(0, 255, 0, 255));
  fixedPal->setEntry(3, rgba(0, 0, 255, 255));
  doc::OctreeMap lookup;
  lookup.regenerateMap(fixedPal.get(), 0);
  EXPECT_EQ(0, lookup.mapColor(10, 20, 30, 0));   // transparent -> mask index 0
  EXPECT_EQ(1, lookup.mapColor(250, 5, 5, 255));  // red -> 1
  EXPECT_EQ(2, lookup.mapColor(10, 240, 10, 255)); // green -> 2
  EXPECT_EQ(3, lookup.mapColor(5, 10, 250, 255)); // blue -> 3

  // Edge cases: clear(), empty lookup, grayscale image with transparent pixels + maskIndex reservation
  lookup.clear();
  EXPECT_EQ(0, lookup.mapColor(10, 20, 30, 255));
  lookup.feedImage(nullptr);

  ImageRef grayImg(Image::create(IMAGE_GRAYSCALE, 8, 8));
  grayImg->clear(graya(0, 0));
  for (int x = 0; x < 8; ++x)
    put_pixel(grayImg.get(), x, 0, graya(uint8_t(x * 32), 255));
  lookup.feedImage(grayImg.get(), true);
  auto grayPal = doc::Palette::create(4);
  lookup.makePalette(grayPal.get(), 4, 0);
  EXPECT_EQ(0, lookup.mapColor(0, 0, 0, 0));
  EXPECT_EQ(rgba(0, 0, 0, 0), grayPal->entry(0));
}
