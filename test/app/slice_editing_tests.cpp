// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#include "tests.h"

#include "app/app.h"
#include "app/cmd/set_frame_tag_repeat.h"
#include "app/cmd/slice_cmds.h"
#include "app/commands/commands.h"
#include "app/commands/params.h"
#include "app/context.h"
#include "app/document.h"
#include "app/document_engine.h"
#include "app/document_undo.h"
#include "app/file/file.h"
#include "app/luau_runner.h"
#include "app/transaction.h"
#include "doc/frame_tag.h"
#include "doc/frame_tags.h"
#include "doc/slice.h"
#include "doc/sprite.h"
#include "doc/test_context.h"

#include <cstdio>
#include <filesystem>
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
  auto dir = std::filesystem::temp_directory_path() / "besprited-slice-editing";
  std::filesystem::create_directories(dir);
  return (dir / name).string();
}
} // namespace

// 1. Undoable low-level slice & tag-repeat Cmds: AddSlice, SetSliceName, SetSliceKey (9-patch + pivot + multi-frame), RemoveSlice, SetFrameTagRepeat.
TEST(SliceEditing, LowLevelCommandsAndUndoRedoRoundTrip)
{
  ensureAppInitialized();
  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(32, 32, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();
  sprite->setTotalFrames(3);

  doc::Slice s;
  s.name = "Button";
  s.flags = 3u; // 9-patch (1) | pivot (2)
  s.reserved = 0u;
  doc::SliceKey k0;
  k0.frame = 0;
  k0.x = 2;
  k0.y = 3;
  k0.width = 20;
  k0.height = 12;
  k0.center = {4, 4, 12, 4};
  k0.pivot = {10, 6};
  s.keys.push_back(k0);

  {
    Transaction tx(&ctx, "Add Slice");
    tx.execute(new cmd::AddSlice(sprite, s));
    tx.commit();
  }
  ASSERT_EQ(1u, sprite->slices().size());
  EXPECT_EQ("Button", sprite->slices()[0].name);
  EXPECT_EQ(3u, sprite->slices()[0].flags);
  EXPECT_EQ(20u, sprite->slices()[0].keys[0].width);

  // Rename slice
  {
    Transaction tx(&ctx, "Rename Slice");
    tx.execute(new cmd::SetSliceName(sprite, 0, "PrimaryButton"));
    tx.commit();
  }
  EXPECT_EQ("PrimaryButton", sprite->slices()[0].name);

  // Add a second frame key & update key 0
  doc::SliceKey k2 = k0;
  k2.frame = 2;
  k2.x = 6;
  k2.y = 7;
  k2.pivot = {12, 8};
  {
    Transaction tx(&ctx, "Set Slice Key");
    tx.execute(new cmd::SetSliceKey(sprite, 0, k2));
    tx.commit();
  }
  ASSERT_EQ(2u, sprite->slices()[0].keys.size());
  EXPECT_EQ(2u, sprite->slices()[0].keys[1].frame);
  EXPECT_EQ(6, sprite->slices()[0].keys[1].x);

  // Remove slice, then undo back through every single step!
  {
    Transaction tx(&ctx, "Remove Slice");
    tx.execute(new cmd::RemoveSlice(sprite, 0));
    tx.commit();
  }
  EXPECT_TRUE(sprite->slices().empty());

  doc->undoHistory()->undo(); // restores slice
  ASSERT_EQ(1u, sprite->slices().size());
  EXPECT_EQ("PrimaryButton", sprite->slices()[0].name);
  ASSERT_EQ(2u, sprite->slices()[0].keys.size());

  doc->undoHistory()->undo(); // removes key 2
  ASSERT_EQ(1u, sprite->slices()[0].keys.size());

  doc->undoHistory()->undo(); // restores "Button"
  EXPECT_EQ("Button", sprite->slices()[0].name);

  doc->undoHistory()->undo(); // removes slice
  EXPECT_TRUE(sprite->slices().empty());

  doc->undoHistory()->redo(); // re-adds "Button"
  ASSERT_EQ(1u, sprite->slices().size());

  // Tag repeat undoable command
  auto* tag = new FrameTag(0, 2);
  tag->setName("Loop");
  tag->setRepeat(1);
  sprite->frameTags().add(tag);
  {
    Transaction tx(&ctx, "Set Tag Repeat");
    tx.execute(new cmd::SetFrameTagRepeat(tag, 5));
    tx.commit();
  }
  EXPECT_EQ(5, tag->repeat());
  doc->undoHistory()->undo();
  EXPECT_EQ(1, tag->repeat());
  doc->undoHistory()->redo();
  EXPECT_EQ(5, tag->repeat());

  doc.close();
}

// 2. Registered UI/headless commands: NewSlice, DuplicateSlice, SliceProperties, RemoveSlice.
TEST(SliceEditing, RegisteredCommandsCreateDuplicateEditAndRemove)
{
  ensureAppInitialized();
  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(24, 24, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();

  app::Command* newSlice = CommandsModule::instance()->getCommandByName(CommandId::NewSlice);
  app::Command* dupSlice = CommandsModule::instance()->getCommandByName(CommandId::DuplicateSlice);
  app::Command* propSlice = CommandsModule::instance()->getCommandByName(CommandId::SliceProperties);
  app::Command* remSlice = CommandsModule::instance()->getCommandByName(CommandId::RemoveSlice);
  ASSERT_NE(nullptr, newSlice);
  ASSERT_NE(nullptr, dupSlice);
  ASSERT_NE(nullptr, propSlice);
  ASSERT_NE(nullptr, remSlice);

  Params pNew;
  pNew.set("name", "Hitbox");
  pNew.set("x", "1");
  pNew.set("y", "2");
  pNew.set("width", "10");
  pNew.set("height", "14");
  pNew.set("pivotX", "5");
  pNew.set("pivotY", "14");
  ctx.executeCommand(newSlice, pNew);

  ASSERT_EQ(1u, sprite->slices().size());
  EXPECT_EQ("Hitbox", sprite->slices()[0].name);
  EXPECT_EQ(2u, sprite->slices()[0].flags); // pivot flag set
  EXPECT_EQ(10u, sprite->slices()[0].keys[0].width);
  EXPECT_EQ(5, sprite->slices()[0].keys[0].pivot[0]);

  Params pDup;
  pDup.set("name", "Hitbox");
  ctx.executeCommand(dupSlice, pDup);
  ASSERT_EQ(2u, sprite->slices().size());
  EXPECT_EQ("Hitbox Copy", sprite->slices()[1].name);

  Params pProp;
  pProp.set("index", "1");
  pProp.set("newName", "Hurtbox");
  pProp.set("x", "3");
  pProp.set("y", "4");
  pProp.set("width", "12");
  pProp.set("height", "12");
  pProp.set("centerX", "2");
  pProp.set("centerY", "2");
  pProp.set("centerWidth", "6");
  pProp.set("centerHeight", "8");
  pProp.set("pivotX", "6");
  pProp.set("pivotY", "6");
  ctx.executeCommand(propSlice, pProp);
  EXPECT_EQ("Hurtbox", sprite->slices()[1].name);
  EXPECT_EQ(3u, sprite->slices()[1].flags); // 9-patch + pivot
  EXPECT_EQ(6u, sprite->slices()[1].keys[0].center[2]);
  EXPECT_EQ(6, sprite->slices()[1].keys[0].pivot[0]);

  Params pRem;
  pRem.set("name", "Hurtbox");
  ctx.executeCommand(remSlice, pRem);
  ASSERT_EQ(1u, sprite->slices().size());
  EXPECT_EQ("Hitbox", sprite->slices()[0].name);

  doc->undoHistory()->undo();
  ASSERT_EQ(2u, sprite->slices().size());
  EXPECT_EQ("Hurtbox", sprite->slices()[1].name);

  doc.close();
}

// 3. Luau sprite:newSlice(...) + DocumentEngine applyScript slice op + tag repeat edit + .aseprite round-trip!
TEST(SliceEditing, LuauAndDocumentEngineCreateMutateAndRoundTripSlicesAndTags)
{
  ensureAppInitialized();
  const std::string outPath = makeTempPath("luau-slices.aseprite");
  std::remove(outPath.c_str());

  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(32, 32, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();
  sprite->setTotalFrames(2);
  auto* tag = new FrameTag(0, 1);
  tag->setName("Idle");
  tag->setRepeat(1);
  sprite->frameTags().add(tag);

  DocumentEngine engine(ctx);
  const std::string luauScript = R"LUAU(
    local s = app.activeSprite
    local sl = s:newSlice(Rectangle(4, 5, 16, 12))
    sl.name = "Panel"
    sl.center = Rectangle(2, 2, 12, 8)
    sl.pivot = Point(8, 6)
    s.tags[1].repeats = 4
  )LUAU";

  LuauRequest req;
  req.source = luauScript;
  auto res = runLuauDrawingScript(sprite, req);
  ASSERT_FALSE(res.plan.empty());

  std::istringstream ss("S1 1 script -1 -1 -1 -1 -1 -1 " + res.plan);
  engine.structure(ss, true);

  ASSERT_EQ(1u, sprite->slices().size());
  EXPECT_EQ("Panel", sprite->slices()[0].name);
  EXPECT_EQ(3u, sprite->slices()[0].flags);
  ASSERT_EQ(1u, sprite->slices()[0].keys.size());
  EXPECT_EQ(4, sprite->slices()[0].keys[0].x);
  EXPECT_EQ(5, sprite->slices()[0].keys[0].y);
  EXPECT_EQ(16u, sprite->slices()[0].keys[0].width);
  EXPECT_EQ(12u, sprite->slices()[0].keys[0].height);
  EXPECT_EQ(12u, sprite->slices()[0].keys[0].center[2]);
  EXPECT_EQ(8, sprite->slices()[0].keys[0].pivot[0]);
  EXPECT_EQ(4, sprite->frameTags().getByName("Idle")->repeat());

  // Also test Luau hydrating & mutating an existing slice!
  {
    LuauRequest req2;
    req2.source = R"LUAU(
      local sl = app.activeSprite.slices[1]
      assert(sl.name == "Panel" and sl.bounds.width == 16 and sl.center.width == 12 and sl.pivot.x == 8)
      sl.name = "PanelV2"
      sl.bounds.width = 20
    )LUAU";
    auto res2 = runLuauDrawingScript(sprite, req2);
    ASSERT_FALSE(res2.plan.empty());
    std::istringstream ss2("S1 2 script -1 -1 -1 -1 -1 -1 " + res2.plan);
    engine.structure(ss2, true);
    EXPECT_EQ("PanelV2", sprite->slices()[0].name);
    EXPECT_EQ(20u, sprite->slices()[0].keys[0].width);
  }

  // Save .aseprite and verify lossless reload!
  doc->setFilename(outPath);
  ASSERT_EQ(0, app::save_document(&ctx, doc.get()));
  doc.close();

  TestContextT<app::Context> rctx;
  ScopedDocument reloaded(app::load_document(&rctx, outPath.c_str(), true));
  ASSERT_NE(nullptr, reloaded);
  ASSERT_EQ(1u, reloaded->sprite()->slices().size());
  EXPECT_EQ("PanelV2", reloaded->sprite()->slices()[0].name);
  EXPECT_EQ(3u, reloaded->sprite()->slices()[0].flags);
  EXPECT_EQ(12u, reloaded->sprite()->slices()[0].keys[0].center[2]);
  EXPECT_EQ(8, reloaded->sprite()->slices()[0].keys[0].pivot[0]);
  EXPECT_EQ(4, reloaded->sprite()->frameTags().getByName("Idle")->repeat());

  reloaded.close();
  std::remove(outPath.c_str());
}
