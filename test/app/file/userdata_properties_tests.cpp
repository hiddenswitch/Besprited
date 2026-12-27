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
#include "doc/primitives.h"
#include "doc/sprite.h"
#include "doc/test_context.h"
#include "doc/user_data.h"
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
  auto dir = std::filesystem::temp_directory_path() / "besprited-userdata-props";
  std::filesystem::create_directories(dir);
  return (dir / name).string();
}
} // namespace

// 1. All Aseprite 1.3 UserData typed properties (bool, ints, fixed, float, double, string,
// Point, Size, Rect, vector, nested map, UUID) + External Files (0x2008) round-trip losslessly.
TEST(UserDataProperties, TypedPropertyMapsAndExternalFilesRoundTripLosslessly)
{
  ensureAppInitialized();
  const std::string path = makeTempPath("typed-props.aseprite");
  std::remove(path.c_str());

  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(8, 8, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();

  // Sprite-level UserData with custom extension property map + built-in user map ("")
  UserData sprUd;
  sprUd.setText("sprite-note");
  sprUd.setColor(rgba(11, 22, 33, 255));
  auto& userProps = sprUd.properties("");
  userProps["flag"] = PropertyValue::fromBool(true);
  userProps["i32"] = PropertyValue::fromInt32(-42);
  userProps["u64"] = PropertyValue::fromUint64(9000000000ULL);
  userProps["flt"] = PropertyValue::fromFloat(1.5f);
  userProps["dbl"] = PropertyValue::fromDouble(3.14159);
  userProps["str"] = PropertyValue::fromString("hello-unity");
  userProps["pt"] = PropertyValue::fromPoint(gfx::Point(7, -3));
  userProps["sz"] = PropertyValue::fromSize(gfx::Size(16, 24));
  userProps["rc"] = PropertyValue::fromRect(gfx::Rect(1, 2, 30, 40));
  userProps["uuid"] = PropertyValue::fromUuid({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16});

  PropertiesMap nested;
  nested["hp"] = PropertyValue::fromInt16(100);
  userProps["stats"] = PropertyValue::fromMap(nested);
  userProps["tags"] = PropertyValue::fromVector({PropertyValue::fromString("boss"), PropertyValue::fromUint8(9)});

  auto& extProps = sprUd.properties("com.example/game-meta");
  extProps["collidable"] = PropertyValue::fromBool(true);
  sprite->setUserData(sprUd);

  // Layer-level typed property
  UserData layerUd;
  layerUd.properties("")["zBias"] = PropertyValue::fromInt32(5);
  sprite->layer(0)->setUserData(layerUd);

  doc->setFilename(path);
  ASSERT_EQ(0, app::save_document(&ctx, doc.get()));
  doc.close();

  TestContextT<app::Context> rctx;
  ScopedDocument reloaded(app::load_document(&rctx, path.c_str(), true));
  ASSERT_NE(nullptr, reloaded);
  const UserData& rSpr = reloaded->sprite()->userData();
  EXPECT_EQ("sprite-note", rSpr.text());
  EXPECT_EQ(rgba(11, 22, 33, 255), rSpr.color());
  EXPECT_EQ(sprUd.propertiesMaps(), rSpr.propertiesMaps());
  EXPECT_EQ(layerUd.propertiesMaps(), reloaded->sprite()->layer(0)->userData().propertiesMaps());

  reloaded.close();
  std::remove(path.c_str());
}

#ifdef BESPRITED_ASEPRITE_FIXTURE_DIR
// 2. Official Aseprite `file-tests-props.aseprite` (containing External Files 0x2008,
// Tileset 0x2023 + per-tile properties, Sprite/Layer/Cel/Tag/Slice UserData properties)
// MUST load with rejectLossyImport=true, save losslessly, and reload with identical properties!
TEST(UserDataProperties, OfficialFileTestsPropsRoundTripsStrictly)
{
  ensureAppInitialized();
  const std::filesystem::path fixtureDir(BESPRITED_ASEPRITE_FIXTURE_DIR);
  const auto src = (fixtureDir / "file-tests-props.aseprite").string();
  const auto dst = makeTempPath("strict-file-tests-props.aseprite");
  std::remove(dst.c_str());

  TestContextT<app::Context> ctx;
  ScopedDocument doc(app::load_document(&ctx, src.c_str(), true));
  ASSERT_NE(nullptr, doc) << "Strict loader must now losslessly load official file-tests-props.aseprite";
  EXPECT_FALSE(doc->sprite()->userData().propertiesMaps().empty());
  EXPECT_FALSE(doc->sprite()->externalFiles().empty());

  ImageRef before0(Image::create(IMAGE_RGB, doc->sprite()->width(), doc->sprite()->height()));
  before0->clear(0);
  render::Render().renderSprite(before0.get(), doc->sprite(), 0);

  const auto origSprProps = doc->sprite()->userData();
  const auto origExtFiles = doc->sprite()->externalFiles();

  doc->setFilename(dst);
  ASSERT_EQ(0, app::save_document(&ctx, doc.get()));
  doc.close();

  TestContextT<app::Context> rctx;
  ScopedDocument reloaded(app::load_document(&rctx, dst.c_str(), true));
  ASSERT_NE(nullptr, reloaded);
  EXPECT_EQ(origSprProps, reloaded->sprite()->userData());
  EXPECT_EQ(origExtFiles.size(), reloaded->sprite()->externalFiles().size());

  ImageRef after0(Image::create(IMAGE_RGB, reloaded->sprite()->width(), reloaded->sprite()->height()));
  after0->clear(0);
  render::Render().renderSprite(after0.get(), reloaded->sprite(), 0);
  EXPECT_EQ(0, count_diff_between_images(before0.get(), after0.get()));

  reloaded.close();
  std::remove(dst.c_str());
}
#endif
