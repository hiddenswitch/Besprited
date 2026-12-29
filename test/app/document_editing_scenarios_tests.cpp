// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#include "tests.h"

#include "app/app.h"
#include "app/context.h"
#include "app/document.h"
#include "app/document_api.h"
#include "app/document_engine.h"
#include "app/document_undo.h"
#include "app/file/file.h"
#include "app/transaction.h"
#include "base/fs.h"
#include "doc/cel.h"
#include "doc/frame_tag.h"
#include "doc/image.h"
#include "doc/layer.h"
#include "doc/palette.h"
#include "doc/primitives.h"
#include "doc/sprite.h"
#include "doc/test_context.h"
#include "render/render.h"

#include <zlib.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

using namespace app;
using namespace doc;

namespace
{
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
  explicit operator bool() const { return static_cast<bool>(doc); }
  friend bool operator!=(std::nullptr_t, const ScopedDocument& d) { return d.doc != nullptr; }
  friend bool operator!=(const ScopedDocument& d, std::nullptr_t) { return d.doc != nullptr; }
  void close()
  {
    if (doc)
    {
      doc->close();
      doc.reset();
    }
  }
};
using DocumentPtr = ScopedDocument;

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

ImageRef renderComposite(const Sprite* sprite, frame_t frame)
{
  ImageRef out(Image::create(IMAGE_RGB, sprite->width(), sprite->height()));
  out->clear(0);
  render::Render().renderSprite(out.get(), sprite, frame);
  return out;
}

std::string encodePaintV3(int frame, const std::vector<PaintBatchSpec>& batches)
{
  std::ostringstream os;
  os << "V3 " << frame << " " << batches.size() << "\n";
  for (const auto& b : batches)
  {
    os << b.layerIndex << " " << b.pixels.size() << "\n" << b.layerPath << "\n";
    for (const auto& p : b.pixels)
      os << p.x << " " << p.y << " " << p.color << "\n";
  }
  return os.str();
}

std::string encodePaintV4(int frame, const std::vector<PaintBatchSpec>& batches)
{
  std::ostringstream os;
  os << "V4 " << frame << " " << batches.size() << "\n";
  for (const auto& b : batches)
  {
    os << b.layerIndex << " " << b.pixels.size() << "\n" << b.layerPath << "\n";
    for (const auto& p : b.pixels)
      os << p.x << " " << p.y << " " << p.color << " " << (p.paletteIndex ? 1 : 0) << "\n";
  }
  return os.str();
}

// Minimal CRC32 + FNV-1a chained append-only binary log harness modeling the
// zero-SQLite on-disk journal contract (checkpoint .aseprite + framed ops).
struct FramedJournalRecord
{
  uint32_t revision = 0;
  uint64_t prevChain = 0;
  uint64_t chain = 0;
  std::string body; // Canonical V2/V4 paint or S1 structure/script command
};

uint64_t chainHash(uint64_t prev, const std::string& body)
{
  uint64_t h = prev ^ 14695981039346656037ULL;
  for (unsigned char c : body)
  {
    h ^= c;
    h *= 1099511628211ULL;
  }
  return h;
}

constexpr uint32_t kFrameMagic = 0x474C5342u; // 'BSLG'

void appendFramedRecord(std::vector<uint8_t>& blob, const FramedJournalRecord& rec)
{
  std::vector<uint8_t> payload;
  payload.resize(4 + 8 + 8 + rec.body.size());
  std::memcpy(payload.data() + 0, &rec.revision, 4);
  std::memcpy(payload.data() + 4, &rec.prevChain, 8);
  std::memcpy(payload.data() + 12, &rec.chain, 8);
  if (!rec.body.empty())
    std::memcpy(payload.data() + 20, rec.body.data(), rec.body.size());

  const uint32_t len = static_cast<uint32_t>(payload.size());
  const uint32_t crc = static_cast<uint32_t>(::crc32(0L, payload.data(), len));

  const size_t base = blob.size();
  blob.resize(base + 12 + len);
  std::memcpy(blob.data() + base + 0, &kFrameMagic, 4);
  std::memcpy(blob.data() + base + 4, &len, 4);
  std::memcpy(blob.data() + base + 8, &crc, 4);
  std::memcpy(blob.data() + base + 12, payload.data(), len);
}

enum class JournalReadStatus
{
  Ok,
  TruncatedTail,
  CorruptedFrame,
};

struct JournalReadResult
{
  JournalReadStatus status = JournalReadStatus::Ok;
  std::vector<FramedJournalRecord> records;
  size_t validBytes = 0;
};

JournalReadResult readFramedLog(const std::vector<uint8_t>& blob, uint64_t initialChain)
{
  JournalReadResult out;
  size_t off = 0;
  uint64_t expectedPrev = initialChain;
  uint32_t expectedRev = 1;

  while (off < blob.size())
  {
    if (blob.size() - off < 12)
    {
      out.status = JournalReadStatus::TruncatedTail;
      break;
    }
    uint32_t magic = 0, len = 0, crc = 0;
    std::memcpy(&magic, blob.data() + off + 0, 4);
    std::memcpy(&len, blob.data() + off + 4, 4);
    std::memcpy(&crc, blob.data() + off + 8, 4);
    if (magic != kFrameMagic || len < 20)
    {
      out.status = JournalReadStatus::CorruptedFrame;
      return out;
    }
    if (blob.size() - off - 12 < len)
    {
      out.status = JournalReadStatus::TruncatedTail;
      break;
    }
    const uint8_t* payload = blob.data() + off + 12;
    const uint32_t actualCrc = static_cast<uint32_t>(::crc32(0L, payload, len));
    if (actualCrc != crc)
    {
      out.status = JournalReadStatus::CorruptedFrame;
      return out;
    }
    FramedJournalRecord rec;
    std::memcpy(&rec.revision, payload + 0, 4);
    std::memcpy(&rec.prevChain, payload + 4, 8);
    std::memcpy(&rec.chain, payload + 12, 8);
    rec.body.assign(reinterpret_cast<const char*>(payload + 20), len - 20);
    if (rec.revision != expectedRev || rec.prevChain != expectedPrev ||
        rec.chain != chainHash(expectedPrev, rec.body))
    {
      out.status = JournalReadStatus::CorruptedFrame;
      return out;
    }
    expectedPrev = rec.chain;
    ++expectedRev;
    off += 12 + len;
    out.validBytes = off;
    out.records.push_back(std::move(rec));
  }
  return out;
}

void applyCanonicalOp(DocumentEngine& engine, const std::string& body, int* localFrame = nullptr)
{
  std::istringstream in(body);
  if (!body.empty() && body[0] == 'S')
  {
    engine.structure(in, true, localFrame);
  }
  else
  {
    auto req = readPaintRequest(in);
    engine.paint(req, true);
  }
}

std::string makeTempAsePath(const std::string& stem)
{
  auto dir = std::filesystem::temp_directory_path() / "besprited-editing-scenarios";
  std::filesystem::create_directories(dir);
  return (dir / (stem + ".aseprite")).string();
}

void removeIfExists(const std::string& path)
{
  std::error_code ec;
  std::filesystem::remove(path, ec);
}
} // namespace

// Scenario 1: One unified canonical representation — mixed paint, structural ops,
// Lua/script stream, and undo/redo replay identically onto a fresh document AND
// match a saved/reopened native .aseprite file bit-for-bit.
TEST(DocumentEditingScenarios, PaintAndStructureReplayMatchesLiveAndSavedAseprite)
{
  ensureAppInitialized();
  const std::string checkpointPath = makeTempAsePath("scenario1-checkpoint");
  const std::string exportedPath = makeTempAsePath("scenario1-exported");
  removeIfExists(checkpointPath);
  removeIfExists(exportedPath);

  // Create initial 16x16 RGB checkpoint on disk
  {
    TestContextT<app::Context> initCtx;
    DocumentPtr initDoc(static_cast<app::Document*>(initCtx.documents().add(16, 16, ColorMode::RGB)));
    initDoc->setFilename(checkpointPath);
    ASSERT_EQ(0, app::save_document(&initCtx, initDoc.get()));
    initDoc->close();
  }

  // Canonical op stream (same format executed on live writer and cold replay)
  const std::vector<std::string> ops = {
      // rev 1: paint red pixels on layer 0
      encodePaintV4(0, {{0, "", {{1, 1, rgba(220, 40, 40, 255), false}, {2, 1, rgba(220, 40, 40, 255), false}}}}),
      // rev 2: add group "Outlines" at root AFTER Layer 1 (index 0 -> Outlines gets index 1)
      "S1 2 add-group -1 -1 0 -1 -1 -1 Outlines",
      // rev 3: add image layer "Ink" inside group index 1 (Ink gets index 1, Outlines is index 2)
      "S1 3 add-layer -1 1 -1 -1 -1 -1 Ink",
      // rev 4: paint dark ink pixel on "Outlines/Ink" (index 1)
      encodePaintV4(0, {{1, "", {{1, 1, rgba(20, 20, 30, 255), false}, {3, 3, rgba(20, 20, 30, 255), false}}}}),
      // rev 5: rename layer 0 to "Base"
      "S1 5 rename-layer 0 -1 -1 -1 -1 -1 Base",
      // rev 6: hide layer "Ink" (index 1), then undo
      "S1 6 flags 1 -1 -1 0 -1 -1 ",
      // rev 7: undo hiding Ink
      "S1 7 undo 6 -1 -1 -1 -1 -1 ",
      // rev 8: insert a second frame and paint on frame 1
      "S1 8 insert-frame 1 -1 -1 -1 -1 -1 ",
      // rev 9: paint blue on frame 1 layer 0
      encodePaintV4(1, {{0, "", {{4, 4, rgba(30, 90, 240, 255), false}}}}),
  };

  // Run live writer
  TestContextT<app::Context> liveCtx;
  DocumentPtr liveDoc(app::load_document(&liveCtx, checkpointPath.c_str(), true));
  ASSERT_NE(nullptr, liveDoc);
  DocumentEngine liveEngine(liveCtx);
  for (const auto& body : ops)
    applyCanonicalOp(liveEngine, body);

  liveDoc->setFilename(exportedPath);
  ASSERT_EQ(0, app::save_document(&liveCtx, liveDoc.get()));

  ImageRef liveFrame0 = renderComposite(liveDoc->sprite(), 0);
  ImageRef liveFrame1 = renderComposite(liveDoc->sprite(), 1);
  const std::string liveLayers = DocumentEngine::layers(liveDoc->sprite(), nullptr, 0);

  // Cold replay onto a fresh document loaded from initial checkpoint
  TestContextT<app::Context> replayCtx;
  DocumentPtr replayDoc(app::load_document(&replayCtx, checkpointPath.c_str(), true));
  ASSERT_NE(nullptr, replayDoc);
  DocumentEngine replayEngine(replayCtx);
  for (const auto& body : ops)
    applyCanonicalOp(replayEngine, body);

  EXPECT_EQ(liveLayers, DocumentEngine::layers(replayDoc->sprite(), nullptr, 0));
  EXPECT_EQ(0, count_diff_between_images(liveFrame0.get(), renderComposite(replayDoc->sprite(), 0).get()));
  EXPECT_EQ(0, count_diff_between_images(liveFrame1.get(), renderComposite(replayDoc->sprite(), 1).get()));

  // Reopen exported .aseprite directly from disk (with zero journal replay)
  TestContextT<app::Context> diskCtx;
  DocumentPtr diskDoc(app::load_document(&diskCtx, exportedPath.c_str(), true));
  ASSERT_NE(nullptr, diskDoc);
  EXPECT_EQ(liveLayers, DocumentEngine::layers(diskDoc->sprite(), nullptr, 0));
  EXPECT_EQ(0, count_diff_between_images(liveFrame0.get(), renderComposite(diskDoc->sprite(), 0).get()));
  EXPECT_EQ(0, count_diff_between_images(liveFrame1.get(), renderComposite(diskDoc->sprite(), 1).get()));

  diskDoc->close();
  replayDoc->close();
  liveDoc->close();
  removeIfExists(checkpointPath);
  removeIfExists(exportedPath);
}

// Scenario 2: Multi-author disjoint selective undo/redo, overlap conflict protection,
// and non-destructive recovery onto a hidden recovery layer (`S1 ... recover`).
TEST(DocumentEditingScenarios, SelectiveAuthorUndoRedoAndNonDestructiveRecovery)
{
  ensureAppInitialized();
  TestContextT<app::Context> ctx;
  DocumentPtr doc(static_cast<app::Document*>(ctx.documents().add(16, 16, ColorMode::RGB)));
  DocumentEngine engine(ctx);
  Sprite* sprite = doc->sprite();

  const color_t red = rgba(230, 30, 30, 255);
  const color_t green = rgba(30, 220, 60, 255);
  const color_t blue = rgba(40, 80, 240, 255);

  // Alice paints (2,2) red; record preimage for selective undo
  auto alice1 = engine.paint({0, {{0, "", {{2, 2, red, false}}}}, false}, true);
  ASSERT_EQ(1u, alice1.before.size());
  ASSERT_EQ(0u, alice1.before[0].pixels[0].color);

  // Bob paints disjoint pixel (8,8) green
  auto bob1 = engine.paint({0, {{0, "", {{8, 8, green, false}}}}, false}, true);
  ASSERT_EQ(1u, bob1.before.size());

  // Alice selectively undoes (2,2) using her preimage -> Bob's (8,8) MUST remain green!
  engine.paint({0, alice1.before, true}, true);
  auto comp1 = renderComposite(sprite, 0);
  EXPECT_EQ(0u, comp1->getPixel(2, 2));
  EXPECT_EQ(green, comp1->getPixel(8, 8));

  // Alice redoes (2,2) red, then Bob overwrites (2,2) blue (creating an undo conflict)
  engine.paint({0, {{0, "", {{2, 2, red, false}}}}, false}, true);
  engine.paint({0, {{0, "", {{2, 2, blue, false}}}}, false}, true);
  EXPECT_EQ(blue, renderComposite(sprite, 0)->getPixel(2, 2));

  // Instead of clobbering Bob's blue pixel at (2,2), non-destructive recovery (`S1 ... recover`)
  // materializes Alice's recovered pixels onto a new hidden recovery layer!
  std::string recoverBody = encodePaintV3(0, {{0, "", {{2, 2, red, false}}}});
  std::replace(recoverBody.begin(), recoverBody.end(), '\n', '|');
  applyCanonicalOp(engine, "S1 5 recover -1 -1 -1 -1 -1 -1 " + recoverBody);

  // Base composite still shows Bob's blue pixel (recovery layer is hidden by default)
  EXPECT_EQ(blue, renderComposite(sprite, 0)->getPixel(2, 2));
  ASSERT_EQ(LayerIndex(2), sprite->countLayers());
  Layer* recLayer = sprite->indexToLayer(LayerIndex(1));
  ASSERT_NE(nullptr, recLayer);
  EXPECT_FALSE(recLayer->isVisible());
  ASSERT_NE(nullptr, recLayer->cel(0));
  EXPECT_EQ(red, recLayer->cel(0)->image()->getPixel(2 - recLayer->cel(0)->x(), 2 - recLayer->cel(0)->y()));

  // Undoing the recovery removes the recovery layer cleanly
  applyCanonicalOp(engine, "S1 6 undo 5 -1 -1 -1 -1 -1 ");
  EXPECT_EQ(LayerIndex(1), sprite->countLayers());
  EXPECT_EQ(blue, renderComposite(sprite, 0)->getPixel(2, 2));

  doc->close();
}

// Scenario 3: Structural undo/redo across nested groups, layers, and frames,
// verifying permutation tracking and peer localFrame preservation across frame moves.
TEST(DocumentEditingScenarios, StructuralUndoRedoTracksPermutationsAndLocalFrame)
{
  ensureAppInitialized();
  TestContextT<app::Context> ctx;
  DocumentPtr doc(static_cast<app::Document*>(ctx.documents().add(8, 8, ColorMode::RGB)));
  DocumentEngine engine(ctx);
  Sprite* sprite = doc->sprite();

  // Insert frames 1 and 2 (3 total frames), paint distinct marker pixel per frame
  applyCanonicalOp(engine, "S1 1 insert-frame 1 -1 -1 -1 -1 -1 ");
  applyCanonicalOp(engine, "S1 2 insert-frame 2 -1 -1 -1 -1 -1 ");
  ASSERT_EQ(3, sprite->totalFrames());

  const color_t c0 = rgba(10, 0, 0, 255);
  const color_t c1 = rgba(0, 20, 0, 255);
  const color_t c2 = rgba(0, 0, 30, 255);
  engine.paint({0, {{0, "", {{0, 0, c0, false}}}}, false}, true);
  engine.paint({1, {{0, "", {{0, 0, c1, false}}}}, false}, true);
  engine.paint({2, {{0, "", {{0, 0, c2, false}}}}, false}, true);

  // Peer is viewing frame 2; another peer moves frame 2 -> position 0!
  int peerFrame = 2;
  applyCanonicalOp(engine, "S1 3 move-frame 2 -1 0 -1 -1 -1 ", &peerFrame);
  EXPECT_EQ(0, peerFrame);
  EXPECT_EQ(c2, renderComposite(sprite, 0)->getPixel(0, 0));
  EXPECT_EQ(c0, renderComposite(sprite, 1)->getPixel(0, 0));

  // Undo the frame move -> peer's logical frame tracks back to 2!
  applyCanonicalOp(engine, "S1 4 undo 3 -1 -1 -1 -1 -1 ", &peerFrame);
  EXPECT_EQ(2, peerFrame);
  EXPECT_EQ(c0, renderComposite(sprite, 0)->getPixel(0, 0));
  EXPECT_EQ(c2, renderComposite(sprite, 2)->getPixel(0, 0));

  // Redo the frame move -> peer's logical frame tracks back to 0!
  applyCanonicalOp(engine, "S1 5 redo 3 -1 -1 -1 -1 -1 ", &peerFrame);
  EXPECT_EQ(0, peerFrame);
  EXPECT_EQ(c2, renderComposite(sprite, 0)->getPixel(0, 0));

  // Deleting the last image layer must be rejected (invariant!)
  EXPECT_THROW(applyCanonicalOp(engine, "S1 6 delete-layer 0 -1 -1 -1 -1 -1 "), std::runtime_error);
  EXPECT_EQ(LayerIndex(1), sprite->countLayers());

  doc->close();
}

// Scenario 4: Indexed-palette fidelity, non-zero transparent index, and reversible script transactions.
TEST(DocumentEditingScenarios, IndexedPaletteAndScriptTransactionUndoRedo)
{
  ensureAppInitialized();
  TestContextT<app::Context> ctx;
  DocumentPtr doc(static_cast<app::Document*>(ctx.documents().add(8, 8, ColorMode::INDEXED)));
  Sprite* sprite = doc->sprite();
  sprite->setTransparentColor(3);
  Palette* pal = sprite->palette(0);
  pal->resize(4);
  pal->setEntry(0, rgba(10, 10, 10, 255));
  pal->setEntry(1, rgba(200, 40, 40, 255));
  pal->setEntry(2, rgba(40, 200, 80, 255));
  pal->setEntry(3, rgba(0, 0, 0, 0));
  sprite->layer(0)->cel(0)->image()->clear(3);

  DocumentEngine engine(ctx);
  // Paint via RGBA match (index 1) and explicit paletteIndex (index 2)
  engine.paint({0, {{0, "", {{1, 1, rgba(200, 40, 40, 255), false}, {2, 1, 2, true}}}}, false}, true);
  auto comp = renderComposite(sprite, 0);
  EXPECT_EQ(rgba(200, 40, 40, 255), comp->getPixel(1, 1));
  EXPECT_EQ(rgba(40, 200, 80, 255), comp->getPixel(2, 1));

  // Off-palette RGBA must be rejected in indexed mode
  EXPECT_THROW(engine.paint({0, {{0, "", {{3, 1, rgba(123, 123, 123, 255), false}}}}, false}, true),
               std::runtime_error);

  // Script transaction changing palette entry 1 and adding a frame tag, then undo + redo!
  const uint32_t newColor = rgba(255, 220, 0, 255);
  std::ostringstream scriptOp;
  scriptOp << "S1 10 script -1 -1 -1 -1 -1 -1 P 0 4 " << rgba(10, 10, 10, 255) << " " << newColor << " "
           << rgba(40, 200, 80, 255) << " 0 T -1 0 0 0 0 " << rgba(255, 0, 0, 255) << " 49646c65";
  applyCanonicalOp(engine, scriptOp.str());
  EXPECT_EQ(newColor, renderComposite(sprite, 0)->getPixel(1, 1));
  ASSERT_EQ(1u, sprite->frameTags().size());
  EXPECT_EQ("Idle", (*sprite->frameTags().begin())->name());

  applyCanonicalOp(engine, "S1 11 undo 10 -1 -1 -1 -1 -1 ");
  EXPECT_EQ(rgba(200, 40, 40, 255), renderComposite(sprite, 0)->getPixel(1, 1));
  EXPECT_EQ(0u, sprite->frameTags().size());

  applyCanonicalOp(engine, "S1 12 redo 10 -1 -1 -1 -1 -1 ");
  EXPECT_EQ(newColor, renderComposite(sprite, 0)->getPixel(1, 1));
  ASSERT_EQ(1u, sprite->frameTags().size());

  doc->close();
}

// Scenario 5: Zero-SQLite append-only CRC32 + hash-chained log contract:
// clean replay, torn-write tail recovery (SIGKILL), mid-log corruption fail-closed,
// and compacted/lost-prefix checkpoint continuation.
TEST(DocumentEditingScenarios, FramedLogSurvivesTornTailDetectsCorruptionAndCompactsCleanly)
{
  ensureAppInitialized();
  const std::string checkpointPath = makeTempAsePath("scenario5-base");
  const std::string compactedPath = makeTempAsePath("scenario5-compacted");
  removeIfExists(checkpointPath);
  removeIfExists(compactedPath);

  {
    TestContextT<app::Context> initCtx;
    DocumentPtr initDoc(static_cast<app::Document*>(initCtx.documents().add(8, 8, ColorMode::RGB)));
    initDoc->setFilename(checkpointPath);
    ASSERT_EQ(0, app::save_document(&initCtx, initDoc.get()));
    initDoc->close();
  }

  const uint64_t initialChain = 0x123456789ABCDEF0ULL;
  std::vector<uint8_t> logBlob;
  uint64_t head = initialChain;
  auto pushOp = [&](uint32_t rev, const std::string& body)
  {
    const uint64_t next = chainHash(head, body);
    appendFramedRecord(logBlob, {rev, head, next, body});
    head = next;
  };

  pushOp(1, encodePaintV4(0, {{0, "", {{0, 0, rgba(255, 0, 0, 255), false}}}}));
  pushOp(2, encodePaintV4(0, {{0, "", {{1, 0, rgba(0, 255, 0, 255), false}}}}));
  const size_t rev2Offset = logBlob.size();
  pushOp(3, encodePaintV4(0, {{0, "", {{2, 0, rgba(0, 0, 255, 255), false}}}}));

  // 5a. Clean read -> all 3 revisions intact
  auto clean = readFramedLog(logBlob, initialChain);
  ASSERT_EQ(JournalReadStatus::Ok, clean.status);
  ASSERT_EQ(3u, clean.records.size());

  // 5b. Simulate SIGKILL torn write mid-way through revision 3 -> truncates cleanly to revision 2
  std::vector<uint8_t> torn(logBlob.begin(), logBlob.begin() + rev2Offset + 15);
  auto recovered = readFramedLog(torn, initialChain);
  ASSERT_EQ(JournalReadStatus::TruncatedTail, recovered.status);
  ASSERT_EQ(2u, recovered.records.size());
  EXPECT_EQ(rev2Offset, recovered.validBytes);

  TestContextT<app::Context> tornCtx;
  DocumentPtr tornDoc(app::load_document(&tornCtx, checkpointPath.c_str(), true));
  ASSERT_NE(nullptr, tornDoc);
  DocumentEngine tornEngine(tornCtx);
  for (const auto& rec : recovered.records)
    applyCanonicalOp(tornEngine, rec.body);
  auto tornComp = renderComposite(tornDoc->sprite(), 0);
  EXPECT_EQ(rgba(255, 0, 0, 255), tornComp->getPixel(0, 0));
  EXPECT_EQ(rgba(0, 255, 0, 255), tornComp->getPixel(1, 0));
  EXPECT_EQ(0u, tornComp->getPixel(2, 0));

  // 5c. Simulate bit-flip corruption inside revision 2 -> MUST fail closed!
  std::vector<uint8_t> corrupted = logBlob;
  corrupted[rev2Offset - 3] ^= 0xFF;
  auto bad = readFramedLog(corrupted, initialChain);
  EXPECT_EQ(JournalReadStatus::CorruptedFrame, bad.status);

  // 5d. Lost / compacted history: save rev 2 as new .aseprite checkpoint, discard earlier log,
  // open from compacted checkpoint alone, and apply new revision 1 on a fresh chain.
  tornDoc->setFilename(compactedPath);
  ASSERT_EQ(0, app::save_document(&tornCtx, tornDoc.get()));
  tornDoc->close();

  TestContextT<app::Context> compactCtx;
  DocumentPtr compactDoc(app::load_document(&compactCtx, compactedPath.c_str(), true));
  ASSERT_NE(nullptr, compactDoc);
  DocumentEngine compactEngine(compactCtx);
  std::vector<uint8_t> freshLog;
  const uint64_t newChain = 0xCAFEBABE00000001ULL;
  const std::string postCompactOp = encodePaintV4(0, {{0, "", {{3, 0, rgba(255, 255, 0, 255), false}}}});
  appendFramedRecord(freshLog, {1, newChain, chainHash(newChain, postCompactOp), postCompactOp});
  auto freshRead = readFramedLog(freshLog, newChain);
  ASSERT_EQ(JournalReadStatus::Ok, freshRead.status);
  applyCanonicalOp(compactEngine, freshRead.records[0].body);

  auto compactComp = renderComposite(compactDoc->sprite(), 0);
  EXPECT_EQ(rgba(255, 0, 0, 255), compactComp->getPixel(0, 0));
  EXPECT_EQ(rgba(0, 255, 0, 255), compactComp->getPixel(1, 0));
  EXPECT_EQ(rgba(255, 255, 0, 255), compactComp->getPixel(3, 0));

  compactDoc->close();
  removeIfExists(checkpointPath);
  removeIfExists(compactedPath);
}

// Scenario 6: Deterministic time-travel scrubbing — replaying every prefix [0..k]
// (including across structural undo/redo) reproduces the exact composite at revision k.
TEST(DocumentEditingScenarios, TimeTravelReplayMatchesEveryHistoricalSnapshot)
{
  ensureAppInitialized();
  const std::string basePath = makeTempAsePath("scenario6-base");
  removeIfExists(basePath);
  {
    TestContextT<app::Context> initCtx;
    DocumentPtr initDoc(static_cast<app::Document*>(initCtx.documents().add(8, 8, ColorMode::RGB)));
    initDoc->setFilename(basePath);
    ASSERT_EQ(0, app::save_document(&initCtx, initDoc.get()));
    initDoc->close();
  }

  const std::vector<std::string> ops = {
      encodePaintV4(0, {{0, "", {{0, 0, rgba(255, 0, 0, 255), false}}}}),
      "S1 2 add-layer -1 -1 0 -1 -1 -1 Top",
      encodePaintV4(0, {{1, "", {{0, 0, rgba(0, 255, 0, 255), false}}}}),
      "S1 4 flags 1 -1 -1 0 -1 -1 ",
      "S1 5 undo 4 -1 -1 -1 -1 -1 ",
      "S1 6 redo 4 -1 -1 -1 -1 -1 ",
  };

  // Capture live composite at every revision 0..N
  std::vector<ImageRef> expectedSnapshots;
  {
    TestContextT<app::Context> liveCtx;
    DocumentPtr liveDoc(app::load_document(&liveCtx, basePath.c_str(), true));
    ASSERT_NE(nullptr, liveDoc);
    DocumentEngine liveEngine(liveCtx);
    expectedSnapshots.push_back(renderComposite(liveDoc->sprite(), 0));
    for (const auto& op : ops)
    {
      applyCanonicalOp(liveEngine, op);
      expectedSnapshots.push_back(renderComposite(liveDoc->sprite(), 0));
    }
    liveDoc->close();
  }

  // Scrub to every k in [0..N] from cold checkpoint and assert bit-exact match
  for (size_t k = 0; k < expectedSnapshots.size(); ++k)
  {
    TestContextT<app::Context> scrubCtx;
    DocumentPtr scrubDoc(app::load_document(&scrubCtx, basePath.c_str(), true));
    ASSERT_NE(nullptr, scrubDoc);
    DocumentEngine scrubEngine(scrubCtx);
    for (size_t i = 0; i < k; ++i)
      applyCanonicalOp(scrubEngine, ops[i]);
    EXPECT_EQ(0, count_diff_between_images(expectedSnapshots[k].get(), renderComposite(scrubDoc->sprite(), 0).get()))
        << "Mismatch when scrubbing to revision " << k;
    scrubDoc->close();
  }

  removeIfExists(basePath);
}

TEST(DocumentEditingScenarios, WorkshopJsonEscapeLayerResolutionAndPaintValidation)
{
  ensureAppInitialized();

  // Exercise every escape branch in escapeWorkshopJsonString
  const std::string raw = std::string("\"\\\b\f\n\r\t") + char(0x01) + char(0x1f) + "ok";
  EXPECT_EQ("\\\"\\\\\\b\\f\\n\\r\\t\\u0001\\u001fok", escapeWorkshopJsonString(raw));

  TestContextT<app::Context> ctx;
  DocumentPtr doc(static_cast<app::Document*>(ctx.documents().add(8, 8, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();
  Layer* base = sprite->layer(0);

  EXPECT_EQ(base, resolveWorkshopTargetLayer(sprite, base, -1, ""));
  EXPECT_EQ(base, resolveWorkshopTargetLayer(sprite, nullptr, 0, ""));
  EXPECT_EQ(base, resolveWorkshopTargetLayer(sprite, nullptr, -1, base->fullPath()));
  EXPECT_THROW((void)resolveWorkshopTargetLayer(sprite, base, -1, "NoSuch/Layer"), std::runtime_error);
  EXPECT_THROW((void)resolveWorkshopTargetLayer(sprite, base, 99, ""), std::runtime_error);

  // readPaintRequest validation matrix + legacy format
  for (const char* bad : {
           "",
           "V4 0 0\n",
           "V4 0 65\n",
           "V4 0 1\n0 0\n",
           "V4 0 3\n0 16384\n\n",
           "V4 0 1\n0 1\n\nabc",
           "V4 0 1\n0 1\n\n99999999999999999999 0 0 0\n",
           "V4 0 1\n0 1\n\n0 0 1 2\n",
           "V4 0 1\n0 1\n\n0 0 1 0 trailing\n",
           "0 0 0\n",
           "0 0 1\n\nbad",
       })
  {
    std::istringstream in(bad);
    EXPECT_THROW((void)readPaintRequest(in), std::runtime_error) << "Expected error for: " << bad;
  }

  // Valid legacy format with CRLF line endings
  {
    std::istringstream in("0 0 1\r\nLayer 1\r\n2 3 4294967295\n");
    const auto req = readPaintRequest(in);
    EXPECT_FALSE(req.nativePixels);
    EXPECT_EQ(0, req.frame);
    ASSERT_EQ(1u, req.batches.size());
    EXPECT_EQ("Layer 1", req.batches[0].layerPath);
    ASSERT_EQ(1u, req.batches[0].pixels.size());
    EXPECT_EQ(2, req.batches[0].pixels[0].x);
    EXPECT_EQ(3, req.batches[0].pixels[0].y);
  }

  doc->close();
}

TEST(DocumentEditingScenarios, InspectFolderSubtreeFilteringGrayscaleAndGroupOpacity)
{
  ensureAppInitialized();

  // 1. Nested folder hierarchy with group opacity/blend mode + onlyLayers/includeLayers/excludeLayers
  TestContextT<app::Context> ctx;
  DocumentPtr doc(static_cast<app::Document*>(ctx.documents().add(8, 8, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();
  auto* bg = static_cast<LayerImage*>(sprite->layer(0));
  bg->setName("BG");
  put_pixel(bg->cel(0)->image(), 1, 1, rgba(20, 40, 60, 255));

  auto* group = new LayerFolder(sprite);
  group->setName("Char");
  group->setOpacity(128);
  group->setBlendMode(BlendMode::MULTIPLY);
  sprite->folder()->addLayer(group);
  sprite->setAseHeaderFlags(3u);

  auto* subVis = new LayerFolder(sprite);
  subVis->setName("VisibleSub");
  group->addLayer(subVis);

  auto* body = new LayerImage(sprite);
  body->setName("Body");
  auto bodyImg = ImageRef(Image::create(IMAGE_RGB, 8, 8));
  bodyImg->clear(0);
  put_pixel(bodyImg.get(), 2, 2, rgba(200, 100, 50, 255));
  body->addCel(std::make_shared<Cel>(0, bodyImg));
  subVis->addLayer(body);

  auto* subHidden = new LayerFolder(sprite);
  subHidden->setName("HiddenSub");
  subHidden->setVisible(false);
  group->addLayer(subHidden);

  auto* secret = new LayerImage(sprite);
  secret->setName("Secret");
  auto secretImg = ImageRef(Image::create(IMAGE_RGB, 8, 8));
  secretImg->clear(0);
  put_pixel(secretImg.get(), 3, 3, rgba(255, 0, 255, 255));
  secret->addCel(std::make_shared<Cel>(0, secretImg));
  subHidden->addLayer(secret);

  // onlyLayers targeting a LayerFolder enables visible subtree & respects hidden subfolder
  {
    std::istringstream q(R"({"frame":0,"onlyLayers":["Char"],"samples":[{"x":2,"y":2},{"x":3,"y":3}]})");
    const auto [json, rgbaBytes] = DocumentEngine::inspect(sprite, body, 0, q);
    EXPECT_FALSE(json.empty());
    EXPECT_EQ(size_t(8 * 8 * 4), rgbaBytes.size());
    // Secret pixel (3,3) is under HiddenSub so must remain transparent
    const size_t secOff = (3 * 8 + 3) * 4;
    EXPECT_EQ(0u, rgbaBytes[secOff + 3]);
    // Body pixel (2,2) is visible under group opacity 128
    const size_t bodyOff = (2 * 8 + 2) * 4;
    EXPECT_GT(rgbaBytes[bodyOff + 3], 0u);
  }

  // includeLayers targeting a LayerFolder + excludeLayers
  group->setVisible(false);
  {
    std::istringstream q(R"({"frame":0,"includeLayers":["Char"],"excludeLayers":["BG"]})");
    const auto [json, rgbaBytes] = DocumentEngine::inspect(sprite, body, 0, q);
    EXPECT_FALSE(json.empty());
    EXPECT_EQ(0u, rgbaBytes[(1 * 8 + 1) * 4 + 3]); // BG excluded
    EXPECT_GT(rgbaBytes[(2 * 8 + 2) * 4 + 3], 0u); // Char/VisibleSub/Body included
  }

  // Missing layer errors in onlyLayers and includeLayers
  {
    std::istringstream q1(R"({"frame":0,"onlyLayers":["DoesNotExist"]})");
    EXPECT_THROW((void)DocumentEngine::inspect(sprite, body, 0, q1), std::runtime_error);
    std::istringstream q2(R"({"frame":0,"includeLayers":["DoesNotExist"]})");
    EXPECT_THROW((void)DocumentEngine::inspect(sprite, body, 0, q2), std::runtime_error);
  }
  doc->close();

  // 2. Grayscale sprite inspection (covers IMAGE_GRAYSCALE in sampleImageAsRgba)
  DocumentPtr grayDoc(static_cast<app::Document*>(ctx.documents().add(4, 4, ColorMode::GRAYSCALE)));
  Sprite* gs = grayDoc->sprite();
  put_pixel(gs->layer(0)->cel(0)->image(), 1, 1, graya(180, 255));
  {
    std::istringstream q(R"({"frame":0,"samples":[{"x":1,"y":1}]})");
    const auto [json, rgbaBytes] = DocumentEngine::inspect(gs, gs->layer(0), 0, q);
    EXPECT_FALSE(json.empty());
    const size_t off = (1 * 4 + 1) * 4;
    EXPECT_EQ(180u, rgbaBytes[off + 0]);
    EXPECT_EQ(180u, rgbaBytes[off + 1]);
    EXPECT_EQ(180u, rgbaBytes[off + 2]);
    EXPECT_EQ(255u, rgbaBytes[off + 3]);
  }
  grayDoc->close();
}
