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
#include "app/file/file.h"
#include "app/transaction.h"
#include "doc/cel.h"
#include "doc/frame_tag.h"
#include "doc/image.h"
#include "doc/layer.h"
#include "doc/palette.h"
#include "doc/primitives.h"
#include "doc/slice.h"
#include "doc/sprite.h"
#include "doc/test_context.h"
#include "doc/user_data.h"
#include "render/render.h"

#include <zlib.h>

#include <cstdint>
#include <cstring>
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

std::string makeTempPath(const std::string& name)
{
  auto dir = std::filesystem::temp_directory_path() / "besprited-ase-ecosystem";
  std::filesystem::create_directories(dir);
  return (dir / name).string();
}

std::vector<uint8_t> readAllBytes(const std::string& path)
{
  std::ifstream in(path, std::ios::binary);
  EXPECT_TRUE(in.good()) << "Failed to open " << path;
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

uint16_t u16(const std::vector<uint8_t>& b, size_t o)
{
  return uint16_t(b[o]) | (uint16_t(b[o + 1]) << 8);
}

int16_t s16(const std::vector<uint8_t>& b, size_t o)
{
  return static_cast<int16_t>(u16(b, o));
}

uint32_t u32(const std::vector<uint8_t>& b, size_t o)
{
  return uint32_t(b[o]) | (uint32_t(b[o + 1]) << 8) | (uint32_t(b[o + 2]) << 16) | (uint32_t(b[o + 3]) << 24);
}

int32_t s32(const std::vector<uint8_t>& b, size_t o)
{
  return static_cast<int32_t>(u32(b, o));
}

struct ParsedLayer
{
  uint16_t flags = 0;
  uint16_t type = 0;
  uint16_t childLevel = 0;
  uint16_t blendMode = 0;
  uint8_t opacity = 0;
  std::string name;
};

struct ParsedCel
{
  int frame = 0;
  uint16_t layerIndex = 0;
  int16_t x = 0;
  int16_t y = 0;
  uint8_t opacity = 0;
  uint16_t celType = 0;
  uint16_t linkFrame = 0;
  uint16_t width = 0;
  uint16_t height = 0;
  std::vector<uint8_t> pixels;
};

struct ParsedTag
{
  uint16_t from = 0;
  uint16_t to = 0;
  uint8_t aniDir = 0;
  uint16_t repeat = 0;
  std::string name;
};

struct ParsedSlice
{
  uint32_t flags = 0;
  std::string name;
  uint32_t keyCount = 0;
};

struct AseBinarySpecReport
{
  uint16_t frames = 0;
  uint16_t width = 0;
  uint16_t height = 0;
  uint16_t depth = 0;
  uint32_t flags = 0;
  uint8_t transparentIndex = 0;
  uint16_t ncolors = 0;
  std::vector<ParsedLayer> layers;
  std::vector<ParsedCel> cels;
  std::vector<ParsedTag> tags;
  std::vector<ParsedSlice> slices;
  int paletteChunks = 0;
  int userDataChunks = 0;
  int linkedCels = 0;
  int compressedCels = 0;
};

// Independent binary conformance validator against the official Aseprite .ase/.aseprite
// specification (matching what Unity com.unity.2d.aseprite, Godot Aseprite Wizard, and
// upstream Aseprite 1.3+ require on load).
AseBinarySpecReport validateAsepriteBinarySpec(const std::vector<uint8_t>& b)
{
  AseBinarySpecReport rep;
  EXPECT_GE(b.size(), 128u) << "File shorter than 128-byte ASE header";
  if (b.size() < 128u)
    return rep;

  const uint32_t fileSize = u32(b, 0);
  const uint16_t magic = u16(b, 4);
  rep.frames = u16(b, 6);
  rep.width = u16(b, 8);
  rep.height = u16(b, 10);
  rep.depth = u16(b, 12);
  rep.flags = u32(b, 14);
  rep.transparentIndex = b[28];
  rep.ncolors = u16(b, 32);

  EXPECT_EQ(fileSize, b.size()) << "Header file_size must equal exact byte length";
  EXPECT_EQ(0xA5E0u, magic) << "Header magic must be 0xA5E0";
  EXPECT_GE(rep.frames, 1u);
  EXPECT_GE(rep.width, 1u);
  EXPECT_GE(rep.height, 1u);
  EXPECT_TRUE(rep.depth == 8u || rep.depth == 16u || rep.depth == 32u) << "Unsupported color depth: " << rep.depth;
  EXPECT_NE(0u, rep.flags & 1u) << "ASE_FILE_FLAG_LAYER_WITH_OPACITY (bit 0) should be set";

  size_t pos = 128;
  for (uint16_t f = 0; f < rep.frames; ++f)
  {
    EXPECT_LE(pos + 16, b.size()) << "Truncated frame header at frame " << f;
    if (pos + 16 > b.size())
      break;
    const uint32_t frameBytes = u32(b, pos + 0);
    const uint16_t frameMagic = u16(b, pos + 4);
    const uint16_t oldChunks = u16(b, pos + 6);
    const uint32_t newChunks = u32(b, pos + 12);
    const uint32_t chunkCount = newChunks ? newChunks : oldChunks;

    EXPECT_EQ(0xF1FAu, frameMagic) << "Frame magic must be 0xF1FA at frame " << f;
    EXPECT_GE(frameBytes, 16u);
    EXPECT_LE(pos + frameBytes, b.size()) << "Frame extends past EOF at frame " << f;
    const size_t frameEnd = pos + frameBytes;
    size_t cpos = pos + 16;

    for (uint32_t ci = 0; ci < chunkCount; ++ci)
    {
      EXPECT_LE(cpos + 6, frameEnd) << "Chunk header past frame end at frame " << f << " chunk " << ci;
      if (cpos + 6 > frameEnd)
        break;
      const uint32_t chunkSize = u32(b, cpos + 0);
      const uint16_t chunkType = u16(b, cpos + 4);
      EXPECT_GE(chunkSize, 6u);
      EXPECT_LE(cpos + chunkSize, frameEnd) << "Chunk body past frame end";
      const size_t dataStart = cpos + 6;
      const size_t dataEnd = cpos + chunkSize;

      if (chunkType == 0x2004) // Layer
      {
        EXPECT_EQ(0, f) << "Layer chunks belong in frame 0";
        EXPECT_GE(dataEnd - dataStart, 18u);
        ParsedLayer l;
        l.flags = u16(b, dataStart + 0);
        l.type = u16(b, dataStart + 2);
        l.childLevel = u16(b, dataStart + 4);
        l.blendMode = u16(b, dataStart + 10);
        l.opacity = b[dataStart + 12];
        const uint16_t nameLen = u16(b, dataStart + 16);
        EXPECT_LE(dataStart + 18 + nameLen, dataEnd);
        l.name.assign(reinterpret_cast<const char*>(b.data() + dataStart + 18), nameLen);
        EXPECT_LE(l.type, 2u);
        if (rep.layers.empty())
          EXPECT_EQ(0u, l.childLevel) << "First layer must have childLevel == 0";
        else
          EXPECT_LE(l.childLevel, rep.layers.back().childLevel + 1u)
              << "Layer childLevel jumped more than +1 (invalid group tree)";
        rep.layers.push_back(std::move(l));
      }
      else if (chunkType == 0x2005) // Cel
      {
        EXPECT_GE(dataEnd - dataStart, 16u);
        ParsedCel cel;
        cel.frame = f;
        cel.layerIndex = u16(b, dataStart + 0);
        cel.x = s16(b, dataStart + 2);
        cel.y = s16(b, dataStart + 4);
        cel.opacity = b[dataStart + 6];
        cel.celType = u16(b, dataStart + 7);
        EXPECT_LT(cel.layerIndex, rep.layers.size()) << "Cel references out-of-range layer index";
        if (cel.celType == 1) // Linked cel
        {
          EXPECT_GE(dataEnd - dataStart, 18u);
          cel.linkFrame = u16(b, dataStart + 16);
          EXPECT_LT(cel.linkFrame, f) << "Linked cel must reference a strictly earlier frame (Unity importer requirement)";
          ++rep.linkedCels;
        }
        else if (cel.celType == 2) // Compressed image cel
        {
          EXPECT_GE(dataEnd - dataStart, 20u);
          cel.width = u16(b, dataStart + 16);
          cel.height = u16(b, dataStart + 18);
          EXPECT_GE(cel.width, 1u);
          EXPECT_GE(cel.height, 1u);
          const uLongf expectedLen = uLongf(cel.width) * uLongf(cel.height) * uLongf(rep.depth / 8);
          cel.pixels.resize(expectedLen);
          uLongf outLen = expectedLen;
          const int zrc = ::uncompress(cel.pixels.data(), &outLen, b.data() + dataStart + 20,
                                       uLong(dataEnd - (dataStart + 20)));
          EXPECT_EQ(Z_OK, zrc) << "Compressed cel zlib stream failed to decompress";
          EXPECT_EQ(expectedLen, outLen) << "Decompressed cel size mismatch";
          ++rep.compressedCels;
        }
        else if (cel.celType == 0) // Raw image cel
        {
          EXPECT_GE(dataEnd - dataStart, 20u);
          cel.width = u16(b, dataStart + 16);
          cel.height = u16(b, dataStart + 18);
          const size_t expectedLen = size_t(cel.width) * size_t(cel.height) * size_t(rep.depth / 8);
          EXPECT_EQ(expectedLen, dataEnd - (dataStart + 20));
          cel.pixels.assign(b.begin() + dataStart + 20, b.begin() + dataEnd);
        }
        rep.cels.push_back(std::move(cel));
      }
      else if (chunkType == 0x2018) // Tags
      {
        EXPECT_GE(dataEnd - dataStart, 10u);
        const uint16_t count = u16(b, dataStart + 0);
        size_t tp = dataStart + 10;
        for (uint16_t ti = 0; ti < count; ++ti)
        {
          EXPECT_LE(tp + 19, dataEnd);
          ParsedTag t;
          t.from = u16(b, tp + 0);
          t.to = u16(b, tp + 2);
          t.aniDir = b[tp + 4];
          t.repeat = u16(b, tp + 5);
          const uint16_t nameLen = u16(b, tp + 17);
          EXPECT_LE(tp + 19 + nameLen, dataEnd);
          t.name.assign(reinterpret_cast<const char*>(b.data() + tp + 19), nameLen);
          EXPECT_LE(t.from, t.to);
          EXPECT_LT(t.to, rep.frames);
          EXPECT_LE(t.aniDir, 2u);
          tp += 19 + nameLen;
          rep.tags.push_back(std::move(t));
        }
        EXPECT_EQ(tp, dataEnd) << "Tags chunk has trailing unparsed bytes";
      }
      else if (chunkType == 0x2019) // Palette
      {
        EXPECT_GE(dataEnd - dataStart, 20u);
        const uint32_t palSize = u32(b, dataStart + 0);
        const uint32_t firstIdx = u32(b, dataStart + 4);
        const uint32_t lastIdx = u32(b, dataStart + 8);
        EXPECT_LE(firstIdx, lastIdx);
        EXPECT_LT(lastIdx, palSize);
        size_t pp = dataStart + 20;
        for (uint32_t pi = firstIdx; pi <= lastIdx; ++pi)
        {
          EXPECT_LE(pp + 6, dataEnd);
          const uint16_t eflags = u16(b, pp + 0);
          pp += 6;
          if (eflags & 1u)
          {
            EXPECT_LE(pp + 2, dataEnd);
            const uint16_t nlen = u16(b, pp);
            pp += 2 + nlen;
            EXPECT_LE(pp, dataEnd);
          }
        }
        EXPECT_EQ(pp, dataEnd) << "Palette chunk has trailing unparsed bytes";
        ++rep.paletteChunks;
      }
      else if (chunkType == 0x2020) // User Data
      {
        EXPECT_GE(dataEnd - dataStart, 4u);
        const uint32_t uflags = u32(b, dataStart + 0);
        size_t up = dataStart + 4;
        if (uflags & 1u)
        {
          EXPECT_LE(up + 2, dataEnd);
          const uint16_t tlen = u16(b, up);
          up += 2 + tlen;
        }
        if (uflags & 2u)
        {
          up += 4;
        }
        EXPECT_LE(up, dataEnd);
        ++rep.userDataChunks;
      }
      else if (chunkType == 0x2022) // Slice
      {
        EXPECT_GE(dataEnd - dataStart, 14u);
        ParsedSlice sl;
        sl.keyCount = u32(b, dataStart + 0);
        sl.flags = u32(b, dataStart + 4);
        const uint16_t nameLen = u16(b, dataStart + 12);
        EXPECT_LE(dataStart + 14 + nameLen, dataEnd);
        sl.name.assign(reinterpret_cast<const char*>(b.data() + dataStart + 14), nameLen);
        size_t sp = dataStart + 14 + nameLen;
        for (uint32_t ki = 0; ki < sl.keyCount; ++ki)
        {
          EXPECT_LE(sp + 20, dataEnd);
          const uint32_t keyFrame = u32(b, sp + 0);
          const uint32_t kw = u32(b, sp + 12);
          const uint32_t kh = u32(b, sp + 16);
          EXPECT_LT(keyFrame, rep.frames);
          EXPECT_GE(kw, 1u);
          EXPECT_GE(kh, 1u);
          sp += 20;
          if (sl.flags & 1u) // 9-patches center
          {
            EXPECT_LE(sp + 16, dataEnd);
            sp += 16;
          }
          if (sl.flags & 2u) // pivot
          {
            EXPECT_LE(sp + 8, dataEnd);
            sp += 8;
          }
        }
        EXPECT_EQ(sp, dataEnd) << "Slice chunk has trailing unparsed bytes";
        rep.slices.push_back(std::move(sl));
      }

      cpos = dataEnd;
    }
    EXPECT_EQ(cpos, frameEnd) << "Frame chunks did not sum to exact frame byte length";
    pos = frameEnd;
  }
  EXPECT_EQ(pos, b.size()) << "Trailing garbage bytes after final frame";
  return rep;
}
} // namespace

// 1. All 3 color modes (32bpp RGBA, 8bpp Indexed w/ non-zero transparent index, 16bpp Grayscale)
// conform strictly to the .aseprite binary specification and round-trip losslessly.
TEST(AseEcosystemCompat, AllColorModesConformToBinarySpecAndRoundTrip)
{
  ensureAppInitialized();
  struct ModeSpec
  {
    ColorMode mode;
    PixelFormat expectedFormat;
    uint16_t expectedDepth;
    const char* file;
  };
  const ModeSpec modes[] = {
      {ColorMode::RGB, IMAGE_RGB, 32, "compat-rgba.aseprite"},
      {ColorMode::INDEXED, IMAGE_INDEXED, 8, "compat-indexed.aseprite"},
      {ColorMode::GRAYSCALE, IMAGE_GRAYSCALE, 16, "compat-gray.aseprite"},
  };

  for (const auto& m : modes)
  {
    const std::string path = makeTempPath(m.file);
    std::remove(path.c_str());

    TestContextT<app::Context> ctx;
    ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(12, 10, m.mode)));
    Sprite* sprite = doc->sprite();
    if (m.mode == ColorMode::INDEXED)
    {
      sprite->setTransparentColor(5);
      Palette* pal = sprite->palette(0);
      pal->resize(8);
      pal->setEntry(0, rgba(0, 0, 0, 255));
      pal->setEntry(1, rgba(220, 40, 50, 255));
      pal->setEntry(5, rgba(0, 0, 0, 0));
      pal->setEntryName(1, "Ruby");
      sprite->layer(0)->cel(0)->image()->clear(5);
      put_pixel(sprite->layer(0)->cel(0)->image(), 3, 4, 1);
    }
    else if (m.mode == ColorMode::RGB)
    {
      put_pixel(sprite->layer(0)->cel(0)->image(), 3, 4, rgba(12, 34, 56, 200));
    }
    else
    {
      put_pixel(sprite->layer(0)->cel(0)->image(), 3, 4, graya(180, 255));
    }

    doc->setFilename(path);
    ASSERT_EQ(0, app::save_document(&ctx, doc.get()));
    doc.close();

    const auto bytes = readAllBytes(path);
    const auto rep = validateAsepriteBinarySpec(bytes);
    EXPECT_EQ(m.expectedDepth, rep.depth);
    EXPECT_EQ(12u, rep.width);
    EXPECT_EQ(10u, rep.height);
    if (m.mode == ColorMode::INDEXED)
    {
      EXPECT_EQ(5u, rep.transparentIndex);
      EXPECT_GE(rep.paletteChunks, 1);
    }

    TestContextT<app::Context> reloadCtx;
    ScopedDocument reloaded(app::load_document(&reloadCtx, path.c_str(), true));
    ASSERT_NE(nullptr, reloaded);
    EXPECT_EQ(m.expectedFormat, reloaded->sprite()->pixelFormat());
    if (m.mode == ColorMode::INDEXED)
    {
      EXPECT_EQ(5u, reloaded->sprite()->transparentColor());
      EXPECT_EQ("Ruby", reloaded->sprite()->palette(0)->entryName(1));
      EXPECT_EQ(1u, reloaded->sprite()->layer(0)->cel(0)->image()->getPixel(3, 4));
    }
    reloaded.close();
    std::remove(path.c_str());
  }
}

// 2. Nested groups, blend modes, opacity, flags, negative-offset cels, and user data
// conform to exact Aseprite binary chunks (required by Unity 2D Aseprite Importer).
TEST(AseEcosystemCompat, NestedGroupsBlendModesNegativeCelOffsetsAndUserData)
{
  ensureAppInitialized();
  const std::string path = makeTempPath("compat-hierarchy.aseprite");
  std::remove(path.c_str());

  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(24, 24, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();
  auto* base = static_cast<LayerImage*>(sprite->layer(0));
  base->setName("Base");
  base->setOpacity(200);
  base->setBlendMode(BlendMode::MULTIPLY);
  UserData layerUd;
  layerUd.setText("layer-meta");
  layerUd.setColor(rgba(10, 20, 30, 255));
  base->setUserData(layerUd);

  // Offset cel starting at negative coordinates (-4, -3)
  ImageRef offImg(Image::create(IMAGE_RGB, 10, 10));
  offImg->clear(rgba(255, 100, 50, 255));
  auto offCel = std::make_shared<Cel>(0, offImg);
  offCel->setPosition(-4, -3);
  offCel->setOpacity(180);
  UserData celUd;
  celUd.setText("cel-meta");
  celUd.setColor(rgba(40, 50, 60, 255));
  offCel->data()->setUserData(celUd);
  base->removeCel(base->cel(0));
  base->addCel(offCel);

  // Nested group -> child group -> image leaf
  auto* g1 = new LayerFolder(sprite);
  g1->setName("Character");
  g1->setCollapsed(true);
  auto* g2 = new LayerFolder(sprite);
  g2->setName("Armor");
  auto* leaf = new LayerImage(sprite);
  leaf->setName("Helmet");
  leaf->setVisible(false);
  ImageRef helmImg(Image::create(IMAGE_RGB, 6, 6));
  helmImg->clear(rgba(80, 90, 220, 255));
  auto helmCel = std::make_shared<Cel>(0, helmImg);
  helmCel->setPosition(5, 6);
  leaf->addCel(helmCel);

  sprite->folder()->addLayer(g1);
  g1->addLayer(g2);
  g2->addLayer(leaf);

  doc->setFilename(path);
  ASSERT_EQ(0, app::save_document(&ctx, doc.get()));
  doc.close();

  const auto bytes = readAllBytes(path);
  const auto rep = validateAsepriteBinarySpec(bytes);
  ASSERT_EQ(4u, rep.layers.size());
  // Binary layer chunk ordering: Base (level 0), Character (level 0, group), Armor (level 1, group), Helmet (level 2, image)
  EXPECT_EQ("Base", rep.layers[0].name);
  EXPECT_EQ(0u, rep.layers[0].childLevel);
  EXPECT_EQ(200u, rep.layers[0].opacity);
  EXPECT_EQ("Character", rep.layers[1].name);
  EXPECT_EQ(1u, rep.layers[1].type);
  EXPECT_EQ(0u, rep.layers[1].childLevel);
  EXPECT_EQ("Armor", rep.layers[2].name);
  EXPECT_EQ(1u, rep.layers[2].type);
  EXPECT_EQ(1u, rep.layers[2].childLevel);
  EXPECT_EQ("Helmet", rep.layers[3].name);
  EXPECT_EQ(0u, rep.layers[3].type);
  EXPECT_EQ(2u, rep.layers[3].childLevel);
  EXPECT_GE(rep.userDataChunks, 2);

  // Check negative offset cel preserved in raw binary chunk
  ASSERT_EQ(2u, rep.cels.size());
  EXPECT_EQ(-4, rep.cels[0].x);
  EXPECT_EQ(-3, rep.cels[0].y);
  EXPECT_EQ(180u, rep.cels[0].opacity);

  // Reload and confirm lossless restoration
  TestContextT<app::Context> rctx;
  ScopedDocument reloaded(app::load_document(&rctx, path.c_str(), true));
  ASSERT_NE(nullptr, reloaded);
  auto* rBase = static_cast<LayerImage*>(reloaded->sprite()->findLayerByPath("Base"));
  ASSERT_NE(nullptr, rBase);
  EXPECT_EQ(BlendMode::MULTIPLY, rBase->blendMode());
  EXPECT_EQ(200, rBase->opacity());
  EXPECT_EQ("layer-meta", rBase->userData().text());
  EXPECT_EQ(-4, rBase->cel(0)->x());
  EXPECT_EQ(-3, rBase->cel(0)->y());
  EXPECT_EQ("cel-meta", rBase->cel(0)->data()->userData().text());
  EXPECT_NE(nullptr, reloaded->sprite()->findLayerByPath("Character/Armor/Helmet"));
  reloaded.close();
  std::remove(path.c_str());
}

// 3. Linked cels (0x2005 type=1), Frame Tags (0x2018), and 9-slice + Pivot Slices (0x2022)
// survive DocumentEngine shared edits and emit strictly spec-compliant binary chunks.
TEST(AseEcosystemCompat, LinkedCelsTagsAndSlicesSurviveSharedDocumentEngineEdits)
{
  ensureAppInitialized();
  const std::string path = makeTempPath("compat-linked-slices-tags.aseprite");
  std::remove(path.c_str());

  TestContextT<app::Context> ctx;
  ScopedDocument doc(static_cast<app::Document*>(ctx.documents().add(32, 32, ColorMode::RGB)));
  Sprite* sprite = doc->sprite();
  sprite->setTotalFrames(3);
  sprite->setFrameDuration(0, 80);
  sprite->setFrameDuration(1, 120);
  sprite->setFrameDuration(2, 160);

  // Frame 0 cel linked onto frames 1 and 2 via shared CelData
  auto* layer0 = static_cast<LayerImage*>(sprite->layer(0));
  auto cel0 = layer0->cel(0);
  put_pixel(cel0->image(), 2, 2, rgba(255, 0, 128, 255));
  auto linked1 = Cel::createLink(cel0);
  linked1->setFrame(1);
  layer0->addCel(linked1);
  auto linked2 = Cel::createLink(cel0);
  linked2->setFrame(2);
  layer0->addCel(linked2);

  // Frame tags (forward, ping-pong with repeat)
  auto* tagIdle = new FrameTag(0, 1);
  tagIdle->setName("Idle");
  tagIdle->setAniDir(AniDir::FORWARD);
  tagIdle->setRepeat(0);
  tagIdle->setColor(rgba(0, 200, 100, 255));
  sprite->frameTags().add(tagIdle);

  auto* tagWalk = new FrameTag(1, 2);
  tagWalk->setName("Walk");
  tagWalk->setAniDir(AniDir::PING_PONG);
  tagWalk->setRepeat(3);
  tagWalk->setColor(rgba(200, 100, 0, 255));
  sprite->frameTags().add(tagWalk);

  // 9-slice + pivot slice with 2 frame keys (critical for Unity UI / sprite pivot import)
  doc::Slice uiPanel;
  uiPanel.name = "CardFrame";
  uiPanel.flags = 3; // bit 0 = 9-patch center, bit 1 = pivot
  uiPanel.reserved = 0;
  uiPanel.keys.push_back({0, 2, 2, 28, 28, {4, 4, 20, 20}, {14, 26}});
  uiPanel.keys.push_back({2, 1, 1, 30, 30, {5, 5, 20, 20}, {15, 28}});
  sprite->slices().push_back(uiPanel);

  // Now perform shared DocumentEngine edits on top of this rich sprite!
  DocumentEngine engine(ctx);
  {
    std::istringstream addOverlay("S1 1 add-layer -1 -1 0 -1 -1 -1 FX");
    engine.structure(addOverlay, true);
  }
  engine.paint({0, {{1, "", {{10, 10, rgba(20, 220, 240, 255), false}}}}, false}, true);
  // Undo & redo the structural layer addition to verify metadata isn't disturbed
  {
    std::istringstream u("S1 2 undo 1 -1 -1 -1 -1 -1 ");
    engine.structure(u, true);
    std::istringstream r("S1 3 redo 1 -1 -1 -1 -1 -1 ");
    engine.structure(r, true);
  }
  engine.paint({0, {{1, "", {{11, 10, rgba(20, 220, 240, 255), false}}}}, false}, true);

  doc->setFilename(path);
  ASSERT_EQ(0, app::save_document(&ctx, doc.get()));
  doc.close();

  // Validate raw binary chunks strictly against the .aseprite spec!
  const auto bytes = readAllBytes(path);
  const auto rep = validateAsepriteBinarySpec(bytes);
  EXPECT_EQ(3u, rep.frames);
  EXPECT_EQ(2u, rep.layers.size());
  EXPECT_EQ(2, rep.linkedCels) << "Frames 1 and 2 must remain linked cels pointing to frame 0";
  ASSERT_EQ(2u, rep.tags.size());
  EXPECT_EQ("Idle", rep.tags[0].name);
  EXPECT_EQ("Walk", rep.tags[1].name);
  EXPECT_EQ(2u, rep.tags[1].aniDir);
  EXPECT_EQ(3u, rep.tags[1].repeat);
  ASSERT_EQ(1u, rep.slices.size());
  EXPECT_EQ("CardFrame", rep.slices[0].name);
  EXPECT_EQ(3u, rep.slices[0].flags);
  EXPECT_EQ(2u, rep.slices[0].keyCount);

  // Reload and assert every single field survived losslessly
  TestContextT<app::Context> rctx;
  ScopedDocument reloaded(app::load_document(&rctx, path.c_str(), true));
  ASSERT_NE(nullptr, reloaded);
  auto* rs = reloaded->sprite();
  EXPECT_EQ(3, rs->totalFrames());
  EXPECT_EQ(80, rs->frameDuration(0));
  EXPECT_EQ(120, rs->frameDuration(1));
  EXPECT_EQ(160, rs->frameDuration(2));
  ASSERT_EQ(1u, rs->slices().size());
  EXPECT_EQ("CardFrame", rs->slices()[0].name);
  ASSERT_EQ(2u, rs->slices()[0].keys.size());
  EXPECT_EQ((std::array<uint32_t, 4>{4, 4, 20, 20}), rs->slices()[0].keys[0].center);
  EXPECT_EQ((std::array<int32_t, 2>{14, 26}), rs->slices()[0].keys[0].pivot);
  // Linked cels share the same CelData after reload
  auto* rl0 = static_cast<LayerImage*>(rs->layer(0));
  ASSERT_NE(nullptr, rl0->cel(0));
  ASSERT_NE(nullptr, rl0->cel(1));
  ASSERT_NE(nullptr, rl0->cel(2));
  EXPECT_EQ(rl0->cel(0)->data(), rl0->cel(1)->data());
  EXPECT_EQ(rl0->cel(0)->data(), rl0->cel(2)->data());
  EXPECT_EQ(rgba(255, 0, 128, 255), rl0->cel(0)->image()->getPixel(2, 2));

  reloaded.close();
  std::remove(path.c_str());
}

#ifdef BESPRITED_ASEPRITE_FIXTURE_DIR
namespace
{
ImageRef renderFrameRgba(const Sprite* sprite, frame_t frame)
{
  ImageRef out(Image::create(IMAGE_RGB, sprite->width(), sprite->height()));
  out->clear(0);
  render::Render().renderSprite(out.get(), sprite, frame);
  return out;
}
} // namespace

// 4. All 16 non-tilemap official MIT-licensed Aseprite test suite fixtures load strictly
// (rejectLossyImport=true), save strictly spec-compliant .aseprite files, and round-trip
// with 0 pixel diffs across every frame, layer, tag, slice, and transparent index.
TEST(AseEcosystemCompat, OfficialAsepriteCorpusStrictRoundTripAndBinarySpecConformance)
{
  ensureAppInitialized();
  const std::filesystem::path fixtureDir(BESPRITED_ASEPRITE_FIXTURE_DIR);
  const std::vector<std::string> strictFixtures = {
      "1empty3.aseprite",
      "2f-index-3x3.aseprite",
      "4f-index-4x4.aseprite",
      "abcd.aseprite",
      "bg-index-3.aseprite",
      "cut_paste.aseprite",
      "groups2.aseprite",
      "groups3abc.aseprite",
      "link.aseprite",
      "point2frames.aseprite",
      "point4frames.aseprite",
      "slices-moving.aseprite",
      "slices.aseprite",
      "tags3.aseprite",
      "tags3x123reps.aseprite",
      "z-order.aseprite",
  };

  for (const auto& name : strictFixtures)
  {
    const auto srcPath = (fixtureDir / name).string();
    ASSERT_TRUE(std::filesystem::exists(srcPath)) << "Missing vendored Aseprite fixture: " << srcPath;
    const std::string outPath = makeTempPath("corpus-rt-" + name);
    std::remove(outPath.c_str());

    TestContextT<app::Context> ctx;
    ScopedDocument doc(app::load_document(&ctx, srcPath.c_str(), true));
    ASSERT_NE(nullptr, doc) << "Strict loader failed on official Aseprite fixture: " << name;

    Sprite* orig = doc->sprite();
    const int frameCount = orig->totalFrames();
    const int layerCount = int(orig->countLayers());
    const size_t tagCount = orig->frameTags().size();
    const size_t sliceCount = orig->slices().size();
    const color_t transColor = orig->transparentColor();
    const PixelFormat pixFmt = orig->pixelFormat();

    std::vector<ImageRef> beforeFrames;
    beforeFrames.reserve(size_t(frameCount));
    for (int f = 0; f < frameCount; ++f)
      beforeFrames.push_back(renderFrameRgba(orig, f));

    doc->setFilename(outPath);
    ASSERT_EQ(0, app::save_document(&ctx, doc.get())) << "Failed saving " << name;
    doc.close();

    // Independent binary spec validation of the written .aseprite bytes
    const auto savedBytes = readAllBytes(outPath);
    const auto rep = validateAsepriteBinarySpec(savedBytes);
    EXPECT_EQ(uint16_t(frameCount), rep.frames) << name;
    EXPECT_EQ(size_t(layerCount), rep.layers.size()) << name;
    EXPECT_EQ(tagCount, rep.tags.size()) << name;
    EXPECT_EQ(sliceCount, rep.slices.size()) << name;

    // Reload saved .aseprite and compare every frame pixel-for-pixel
    TestContextT<app::Context> rctx;
    ScopedDocument reloaded(app::load_document(&rctx, outPath.c_str(), true));
    ASSERT_NE(nullptr, reloaded) << "Reload failed on " << name;
    Sprite* after = reloaded->sprite();
    EXPECT_EQ(pixFmt, after->pixelFormat()) << name;
    EXPECT_EQ(transColor, after->transparentColor()) << name;
    EXPECT_EQ(frameCount, after->totalFrames()) << name;
    EXPECT_EQ(layerCount, int(after->countLayers())) << name;
    EXPECT_EQ(tagCount, after->frameTags().size()) << name;
    EXPECT_EQ(sliceCount, after->slices().size()) << name;
    for (int f = 0; f < frameCount; ++f)
    {
      EXPECT_EQ(0, count_diff_between_images(beforeFrames[size_t(f)].get(), renderFrameRgba(after, f).get()))
          << "Pixel divergence after round-trip on " << name << " frame " << f;
    }
    reloaded.close();
    std::remove(outPath.c_str());
  }
}

// 5. Official Aseprite tilemap/custom-property fixtures are guarded against silent lossy overwrite
// in strict mode (rejectLossyImport=true) while still loading cleanly for inspection in non-strict mode.
TEST(AseEcosystemCompat, OfficialAsepriteTilemapFixturesGuardLossyImportAndRenderFallback)
{
  ensureAppInitialized();
  const std::filesystem::path fixtureDir(BESPRITED_ASEPRITE_FIXTURE_DIR);
  const std::vector<std::string> tilemapFixtures = {
      "2x2tilemap2x2tile.aseprite",
      "2x3tilemap-indexed.aseprite",
      "3x2tilemap-grayscale.aseprite",
      "file-tests-props.aseprite",
  };

  for (const auto& name : tilemapFixtures)
  {
    const auto srcPath = (fixtureDir / name).string();
    ASSERT_TRUE(std::filesystem::exists(srcPath)) << "Missing vendored fixture: " << srcPath;

    // Strict mode MUST reject so shared editing never silently destroys tilemaps/extension properties
    {
      TestContextT<app::Context> strictCtx;
      ScopedDocument rejected(app::load_document(&strictCtx, srcPath.c_str(), true));
      EXPECT_EQ(nullptr, rejected.get()) << "Strict loader should refuse lossy tilemap/props import: " << name;
    }

    // Non-strict mode MUST load cleanly and produce a valid renderable sprite
    {
      TestContextT<app::Context> openCtx;
      ScopedDocument loaded(app::load_document(&openCtx, srcPath.c_str(), false));
      ASSERT_NE(nullptr, loaded) << "Non-strict loader failed on " << name;
      EXPECT_GE(loaded->sprite()->width(), 1);
      EXPECT_GE(loaded->sprite()->height(), 1);
      EXPECT_GE(loaded->sprite()->totalFrames(), 1);
      auto img = renderFrameRgba(loaded->sprite(), 0);
      ASSERT_NE(nullptr, img.get());
      loaded.close();
    }
  }
}

// 6. Real editing workflows executed via DocumentEngine on real official Aseprite fixtures
// (nested groups, moving slices, repeated tags, indexed transparent background, linked cels)
// produce strictly valid .aseprite files that reload losslessly.
TEST(AseEcosystemCompat, RealEditingWorkflowsOnOfficialAsepriteFixtures)
{
  ensureAppInitialized();
  const std::filesystem::path fixtureDir(BESPRITED_ASEPRITE_FIXTURE_DIR);

  // Workflow A: groups3abc.aseprite (RGB nested groups) — add a highlight layer inside group "b",
  // paint a stroke, toggle visibility, undo/redo, save, validate binary spec, and reload.
  {
    const auto src = (fixtureDir / "groups3abc.aseprite").string();
    const auto dst = makeTempPath("workflow-groups3abc.aseprite");
    std::remove(dst.c_str());

    TestContextT<app::Context> ctx;
    ScopedDocument doc(app::load_document(&ctx, src.c_str(), true));
    ASSERT_NE(nullptr, doc);
    DocumentEngine engine(ctx);

    {
      std::istringstream op("S1 1 add-layer -1 -1 -1 -1 -1 -1 Highlights");
      engine.structure(op, true);
    }
    engine.paint({0, {{0, "", {{1, 1, rgba(255, 250, 120, 255), false}}}}, false}, true);
    {
      std::istringstream hide("S1 2 flags 0 -1 -1 0 -1 -1 ");
      engine.structure(hide, true);
      std::istringstream unhide("S1 3 undo 2 -1 -1 -1 -1 -1 ");
      engine.structure(unhide, true);
    }

    ImageRef liveFrame = renderFrameRgba(doc->sprite(), 0);
    doc->setFilename(dst);
    ASSERT_EQ(0, app::save_document(&ctx, doc.get()));
    doc.close();

    const auto rep = validateAsepriteBinarySpec(readAllBytes(dst));
    EXPECT_GE(rep.layers.size(), 10u);

    TestContextT<app::Context> rctx;
    ScopedDocument reloaded(app::load_document(&rctx, dst.c_str(), true));
    ASSERT_NE(nullptr, reloaded);
    EXPECT_EQ(0, count_diff_between_images(liveFrame.get(), renderFrameRgba(reloaded->sprite(), 0).get()));
    reloaded.close();
    std::remove(dst.c_str());
  }

  // Workflow B: bg-index-3.aseprite (Indexed with transparent index = 3) — paint valid palette index,
  // verify transparent index & palette survive save/reload without corruption.
  {
    const auto src = (fixtureDir / "bg-index-3.aseprite").string();
    const auto dst = makeTempPath("workflow-bg-index-3.aseprite");
    std::remove(dst.c_str());

    TestContextT<app::Context> ctx;
    ScopedDocument doc(app::load_document(&ctx, src.c_str(), true));
    ASSERT_NE(nullptr, doc);
    ASSERT_EQ(3u, doc->sprite()->transparentColor());
    DocumentEngine engine(ctx);
    // Paint index 1 onto foreground layer (index 1)
    engine.paint({0, {{1, "", {{0, 0, 1, true}}}}, false}, true);
    ImageRef liveFrame = renderFrameRgba(doc->sprite(), 0);

    doc->setFilename(dst);
    ASSERT_EQ(0, app::save_document(&ctx, doc.get()));
    doc.close();

    const auto rep = validateAsepriteBinarySpec(readAllBytes(dst));
    EXPECT_EQ(8u, rep.depth);
    EXPECT_EQ(3u, rep.transparentIndex);

    TestContextT<app::Context> rctx;
    ScopedDocument reloaded(app::load_document(&rctx, dst.c_str(), true));
    ASSERT_NE(nullptr, reloaded);
    EXPECT_EQ(3u, reloaded->sprite()->transparentColor());
    EXPECT_EQ(0, count_diff_between_images(liveFrame.get(), renderFrameRgba(reloaded->sprite(), 0).get()));
    reloaded.close();
    std::remove(dst.c_str());
  }

  // Workflow C: slices-moving.aseprite & tags3x123reps.aseprite — paint edits on top of existing
  // moving slices and repeated tags, confirming slices & tag metadata stay intact after save.
  for (const std::string& name : {"slices-moving.aseprite", "tags3x123reps.aseprite"})
  {
    const auto src = (fixtureDir / name).string();
    const auto dst = makeTempPath("workflow-" + name);
    std::remove(dst.c_str());

    TestContextT<app::Context> ctx;
    ScopedDocument doc(app::load_document(&ctx, src.c_str(), true));
    ASSERT_NE(nullptr, doc);
    const size_t origTags = doc->sprite()->frameTags().size();
    const size_t origSlices = doc->sprite()->slices().size();

    DocumentEngine engine(ctx);
    const bool indexed = doc->sprite()->pixelFormat() == IMAGE_INDEXED;
    engine.paint({0, {{0, "", {{0, 0, indexed ? color_t(1) : rgba(200, 50, 90, 255), indexed}}}}, false}, true);

    ImageRef live0 = renderFrameRgba(doc->sprite(), 0);
    doc->setFilename(dst);
    ASSERT_EQ(0, app::save_document(&ctx, doc.get()));
    doc.close();

    const auto rep = validateAsepriteBinarySpec(readAllBytes(dst));
    EXPECT_EQ(origTags, rep.tags.size()) << name;
    EXPECT_EQ(origSlices, rep.slices.size()) << name;

    TestContextT<app::Context> rctx;
    ScopedDocument reloaded(app::load_document(&rctx, dst.c_str(), true));
    ASSERT_NE(nullptr, reloaded);
    EXPECT_EQ(0, count_diff_between_images(live0.get(), renderFrameRgba(reloaded->sprite(), 0).get())) << name;
    reloaded.close();
    std::remove(dst.c_str());
  }
}
#endif
