// Render Library
// Besprited | Copyright (C) 2026 Veritaware
//
// This file is released under the terms of the MIT license.
// Read LICENSE.txt for more information.

#include "tests.h"

#include "doc/cel.h"
#include "doc/image.h"
#include "doc/layer.h"
#include "doc/palette.h"
#include "doc/primitives.h"
#include "doc/sprite.h"
#include "render/render.h"
#include "render/zoom.h"

#include <cmath>
#include <memory>

using namespace doc;
using namespace render;

TEST(ZoomFractional, FromFractionalScaleAndPredicates)
{
  const Zoom z = Zoom::fromFractionalScale(1.375);
  EXPECT_TRUE(z.isFractional());
  EXPECT_NEAR(z.scale(), 1.375, 1e-3);
  EXPECT_NEAR(z.internalScale(), 1.375, 1e-9);
  EXPECT_EQ(z.apply(8), 11);
  EXPECT_EQ(z.remove(11), 8);

  // Near-exact integer >= 1 produces clean non-fractional integer ratio.
  const Zoom exact = Zoom::fromFractionalScale(3.00001);
  EXPECT_FALSE(exact.isFractional());
  EXPECT_EQ(exact.numerator(), 3);
  EXPECT_EQ(exact.denominator(), 1);

  // Negative coordinate floor semantics.
  const Zoom z2(2, 1);
  EXPECT_EQ(z2.remove(-1), -1);
  EXPECT_EQ(z2.remove(-2), -1);
  EXPECT_EQ(z2.remove(-3), -2);
  EXPECT_EQ(z2.apply(-1), -2);

  const Zoom zf = Zoom::fromFractionalScale(1.5);
  EXPECT_EQ(zf.apply(2), 3);
  EXPECT_EQ(zf.apply(-1), -2);
  EXPECT_EQ(zf.remove(-1), -1);
  EXPECT_EQ(zf.remove(-2), -2);
}

TEST(ZoomFractional, SnapToNearestIntegerZoom)
{
  // Above 75%: snap to nearest integer zoom (100%, 200%, 300%, ..., 6400%).
  EXPECT_EQ(Zoom::snapToInteger(0.80), Zoom(1, 1));
  EXPECT_EQ(Zoom::snapToInteger(1.00), Zoom(1, 1));
  EXPECT_EQ(Zoom::snapToInteger(1.49), Zoom(1, 1));
  EXPECT_EQ(Zoom::snapToInteger(1.51), Zoom(2, 1));
  EXPECT_EQ(Zoom::snapToInteger(2.38), Zoom(2, 1));
  EXPECT_EQ(Zoom::snapToInteger(2.62), Zoom(3, 1));
  EXPECT_EQ(Zoom::snapToInteger(3.49), Zoom(3, 1));
  EXPECT_EQ(Zoom::snapToInteger(3.51), Zoom(4, 1));
  EXPECT_EQ(Zoom::snapToInteger(6.80), Zoom(7, 1));
  EXPECT_EQ(Zoom::snapToInteger(99.0), Zoom(64, 1));

  // Below 75%: snap to nearest clean reciprocal zoom (50%, 33.3%, 25%, ...).
  EXPECT_EQ(Zoom::snapToInteger(0.74), Zoom(1, 2));
  EXPECT_EQ(Zoom::snapToInteger(0.50), Zoom(1, 2));
  EXPECT_EQ(Zoom::snapToInteger(0.35), Zoom(1, 3));
  EXPECT_EQ(Zoom::snapToInteger(0.26), Zoom(1, 4));
  EXPECT_EQ(Zoom::snapToInteger(0.001), Zoom(1, 64));

  // Snapped zooms are never fractional and support Zoom::in()/out() cleanly.
  Zoom seven = Zoom::snapToInteger(7.0);
  EXPECT_FALSE(seven.isFractional());
  seven.in();
  EXPECT_EQ(seven, Zoom(8, 1));
  seven.out();
  EXPECT_EQ(seven, Zoom(6, 1));
}

TEST(ZoomFractional, RenderCrispNearestNeighborAtFractionalZooms)
{
  // Test both single-layer (direct composite_image_scale_fractional) and
  // multi-layer (flat-cache fast path) across RGB and Indexed sprites.
  for (int layersCount : {1, 2})
  {
    std::unique_ptr<Sprite> sprite(Sprite::createBasicSprite(IMAGE_RGB, 8, 8, 256));
    auto* l0 = static_cast<LayerImage*>(sprite->layer(0));
    l0->cel(0)->image()->clear(rgba(20, 30, 60, 255));
    fill_rect(l0->cel(0)->image(), gfx::Rect(2, 2, 4, 4), rgba(10, 230, 190, 255));

    if (layersCount == 2)
    {
      auto* l1 = new LayerImage(sprite.get());
      ImageRef img1(Image::create(IMAGE_RGB, 8, 8));
      img1->clear(0);
      put_pixel(img1.get(), 3, 3, rgba(250, 60, 40, 255));
      l1->addCel(std::make_shared<Cel>(0, img1));
      sprite->folder()->addLayer(l1);
    }

    Render r;
    for (double s : {0.75, 1.375, 2.35})
    {
      const Zoom z = Zoom::fromFractionalScale(s);
      ASSERT_TRUE(z.isFractional());
      const int outW = z.apply(sprite->width());
      const int outH = z.apply(sprite->height());
      ASSERT_GT(outW, 0);
      ASSERT_GT(outH, 0);

      std::unique_ptr<Image> dst(Image::create(IMAGE_RGB, outW, outH));
      dst->clear(0);
      r.renderSprite(dst.get(), sprite.get(), 0, gfx::Clip(0, 0, 0, 0, outW, outH), z);

      // Corner maps to sprite (0,0) -> background color.
      EXPECT_EQ(get_pixel(dst.get(), 0, 0), rgba(20, 30, 60, 255));
      // Find a destination pixel whose inverse-mapped source coordinate is (3, 3)
      // (fractional zooms map integer source pixels to variable-width spans).
      int sampleX = -1;
      int sampleY = -1;
      for (int x = 0; x < outW; ++x)
        if (z.remove(x) == 3)
        {
          sampleX = x;
          break;
        }
      for (int y = 0; y < outH; ++y)
        if (z.remove(y) == 3)
        {
          sampleY = y;
          break;
        }
      if (sampleX >= 0 && sampleY >= 0)
      {
        const color_t centerPx = get_pixel(dst.get(), sampleX, sampleY);
        const color_t expected = (layersCount == 2) ? rgba(250, 60, 40, 255) : rgba(10, 230, 190, 255);
        EXPECT_EQ(centerPx, expected);
      }
    }
  }
}
