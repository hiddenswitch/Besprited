// Copyright (C) 2026 Veritaware
// SPDX-License-Identifier: GPL-2.0-or-later
#include "app/app.h"
#include "app/context.h"
#include "app/document.h"
#include "app/document_engine.h"
#include "app/document_exporter.h"
#include "app/luau_runner.h"
#include "app/file/file.h"
#include "base/base64.h"
#include <JSON.hpp>
#include "doc/frame_tag.h"
#include "doc/layer.h"
#include "doc/layer_tilemap.h"
#include "doc/layers_range.h"
#include "doc/site.h"
#include "doc/sprite.h"
#include "doc/tileset.h"
#include "render/render.h"
#include <cstdio>
#include <fstream>
#include <iostream>
#include <algorithm>
#include "doc/image.h"
#include "doc/cel.h"
#include "doc/palette.h"
#include "doc/primitives.h"
#include <sstream>
#include <memory>

namespace
{
class WorkerContext final : public app::Context
{
  void onGetActiveSite(doc::Site* site) const override
  {
    if (documents().empty())
      return;
    auto* d = documents().back();
    site->document(d);
    site->sprite(d->sprite());
    site->frame(0);
    site->layer(d->sprite()->folder()->getFirstLayer());
  }
};

static void runLuauRpc(std::ostream& out, const doc::Sprite* sprite, std::istream& in)
{
  JSON::Value root = JSON::parse(std::move(in));
  if (!root.isObject())
    throw std::runtime_error("Expected JSON object for luau request");
  JSON::Object& q = root.object();

  app::LuauRequest req;
  if (!q.contains("source") || !q["source"].isString())
    throw std::runtime_error("Invalid Luau source");
  req.source = q["source"].string();
  if (q.contains("name") && q["name"].isString())
    req.filename = q["name"].string();
  if (q.contains("frame") && q["frame"].isNumber())
    req.activeFrame = static_cast<int>(q["frame"]);
  if (q.contains("layer") && q["layer"].isNumber())
    req.activeLayer = static_cast<int>(q["layer"]);
  if (q.contains("params") && q["params"].isObject())
  {
    for (auto& [k, v] : q["params"].object())
    {
      if (!v.isString())
        throw std::runtime_error("Luau params must be string values");
      req.params[k] = v.string();
    }
  }

  const app::LuauResult res = app::runLuauDrawingScript(sprite, req);
  constexpr char hex[] = "0123456789abcdef";
  out << R"({"stdout":")" << app::escapeWorkshopJsonString(res.stdoutText)
      << R"(","saveRequested":)" << (res.saveRequested ? "true" : "false")
      << R"(,"plan":")" << app::escapeWorkshopJsonString(res.plan)
      << R"(","exports":[)";
  for (size_t i = 0; i < res.exports.size(); ++i)
  {
    if (i > 0)
      out << ",";
    const auto& exp = res.exports[i];
    out << "[" << exp.width << "," << exp.height << ",\"";
    for (const uint8_t byte : exp.rgba)
      out << hex[byte >> 4] << hex[byte & 15];
    out << "\"]";
  }
  out << R"(],"stats":{"memoryPeakBytes":)" << res.stats.memoryPeakBytes
      << R"(,"interruptTicks":)" << res.stats.interruptTicks
      << R"(,"elapsedMs":)" << res.stats.elapsedMs << "}}";
}

bool equivalentTag(const doc::FrameTag* a, const doc::FrameTag* b)
{
  if (a->fromFrame() != b->fromFrame() || a->toFrame() != b->toFrame() || a->name() != b->name() ||
      a->color() != b->color() || a->aniDir() != b->aniDir() || a->repeat() != b->repeat())
    return false;
  // When only some tags carry metadata the writer fills missing slots
  // with an empty flags word to keep subsequent chunks aligned.
  const auto& bytes = b->aseUserData();
  return a->aseUserData() == bytes || (a->aseUserData().empty() && bytes.size() == 4 &&
                                       std::all_of(bytes.begin(), bytes.end(), [](uint8_t byte) { return byte == 0; }));
}

bool equivalent(doc::Sprite* a, doc::Sprite* b)
{
  if (a->pixelFormat() != b->pixelFormat() || a->transparentColor() != b->transparentColor() ||
      app::DocumentEngine::layers(a, nullptr, 0) != app::DocumentEngine::layers(b, nullptr, 0))
    return false;
  if (a->totalFrames() != b->totalFrames() || !std::equal(a->frameTags().begin(), a->frameTags().end(),
                                                          b->frameTags().begin(), b->frameTags().end(), equivalentTag))
    return false;
  if (a->slices().size() != b->slices().size())
    return false;
  for (size_t i = 0; i < a->slices().size(); ++i)
  {
    const auto& left = a->slices()[i];
    const auto& right = b->slices()[i];
    if (left.name != right.name || left.flags != right.flags || left.reserved != right.reserved ||
        left.userData != right.userData || left.keys.size() != right.keys.size())
      return false;
    for (size_t j = 0; j < left.keys.size(); ++j)
    {
      const auto& x = left.keys[j];
      const auto& y = right.keys[j];
      if (x.frame != y.frame || x.x != y.x || x.y != y.y || x.width != y.width || x.height != y.height ||
          x.center != y.center || x.pivot != y.pivot)
        return false;
    }
  }
  std::vector<doc::Layer*> layers;
  a->getLayersList(layers);
  for (auto* layer : layers)
  {
    auto* other = b->indexToLayer(a->layerToIndex(layer));
    if (!other || layer->userData() != other->userData())
      return false;
  }
  for (int frame = 0; frame < a->totalFrames(); ++frame)
  {
    if (a->frameDuration(frame) != b->frameDuration(frame) ||
        (a->pixelFormat() == doc::IMAGE_INDEXED && !(*a->palette(frame) == *b->palette(frame))))
      return false;
    for (auto* layer : layers)
    {
      if (!layer->isImage())
        continue;
      auto first = layer->cel(frame);
      auto other = b->indexToLayer(a->layerToIndex(layer))->cel(frame);
      if (bool(first) != bool(other))
        return false;
      if (first && (first->bounds() != other->bounds() || first->opacity() != other->opacity() ||
                    first->data()->userData() != other->data()->userData() || first->links() != other->links() ||
                    doc::count_diff_between_images(first->image(), other->image()) != 0))
        return false;
    }
  }
  return true;
}
} // namespace

// Private stdio protocol. The supervisor owns paths, access, ordering and journal.
int app_main(int argc, char** argv)
{
  if (argc != 3)
    return 2;
  app::App runtime;
  runtime.initializeCoreModulesForTesting();
  WorkerContext ctx;
  std::unique_ptr<app::Document> doc(app::load_document(&ctx, argv[1], true));
  if (!doc)
    return 3;
  app::DocumentEngine engine(ctx);
  auto* sprite = doc->sprite();
  std::string line;
  while (std::getline(std::cin, line))
  {
    try
    {
      std::istringstream in(line);
      std::string op;
      in >> op;
      std::ostringstream out;
      if (op == "ping")
        out << "true";
      else if (op == "luau")
        runLuauRpc(out, sprite, in);
      else if (op == "layers")
        out << engine.layers(sprite, nullptr, 0);
      else if (op == "S1")
      {
        std::istringstream command(line);
        out << engine.structure(command);
      }
      else if (op == "export-sheet")
      {
        JSON::Value root = JSON::parse(std::move(in));
        if (!root.isObject())
          throw std::runtime_error("Expected JSON object for export-sheet");
        JSON::Object& q = root.object();

        app::DocumentExporter exporter;
        std::string sheetType = q.contains("sheetType") && q["sheetType"].isString() ? q["sheetType"].string() : "packed";
        if (sheetType == "horizontal")
          exporter.setSpriteSheetType(app::SpriteSheetType::Horizontal);
        else if (sheetType == "vertical")
          exporter.setSpriteSheetType(app::SpriteSheetType::Vertical);
        else if (sheetType == "rows")
          exporter.setSpriteSheetType(app::SpriteSheetType::Rows);
        else if (sheetType == "columns")
          exporter.setSpriteSheetType(app::SpriteSheetType::Columns);
        else
          exporter.setSpriteSheetType(app::SpriteSheetType::Packed);

        std::string dataFmt = q.contains("format") && q["format"].isString() ? q["format"].string() : "json-hash";
        exporter.setDataFormat(dataFmt == "json-array" ? app::DocumentExporter::JsonArrayDataFormat
                                                       : app::DocumentExporter::JsonHashDataFormat);
        if (q.contains("trim") && q["trim"].isBoolean())
          exporter.setTrimCels(q["trim"].boolean());
        if (q.contains("scale") && q["scale"].isNumber())
          exporter.setScale(std::clamp(static_cast<double>(q["scale"]), 0.25, 16.0));
        if (q.contains("borderPadding") && q["borderPadding"].isNumber())
          exporter.setBorderPadding(std::clamp(static_cast<int>(q["borderPadding"]), 0, 256));
        if (q.contains("shapePadding") && q["shapePadding"].isNumber())
          exporter.setShapePadding(std::clamp(static_cast<int>(q["shapePadding"]), 0, 256));
        if (q.contains("innerPadding") && q["innerPadding"].isNumber())
          exporter.setInnerPadding(std::clamp(static_cast<int>(q["innerPadding"]), 0, 256));
        if (q.contains("ignoreEmpty") && q["ignoreEmpty"].isBoolean())
          exporter.setIgnoreEmptyCels(q["ignoreEmpty"].boolean());

        exporter.setListLayers(!q.contains("listLayers") || !q["listLayers"].isBoolean() || q["listLayers"].boolean());
        exporter.setListFrameTags(!q.contains("listTags") || !q["listTags"].isBoolean() || q["listTags"].boolean());
        exporter.setListSlices(!q.contains("listSlices") || !q["listSlices"].isBoolean() || q["listSlices"].boolean());

        const bool splitLayers = q.contains("splitLayers") && q["splitLayers"].isBoolean() && q["splitLayers"].boolean();
        const bool splitTags = q.contains("splitTags") && q["splitTags"].isBoolean() && q["splitTags"].boolean();
        if (splitTags && !sprite->frameTags().empty())
        {
          for (doc::FrameTag* tag : sprite->frameTags())
          {
            if (splitLayers)
            {
              for (doc::Layer* layer : sprite->layers())
                if (layer->isVisible())
                  exporter.addDocument(doc.get(), layer, tag);
            }
            else
              exporter.addDocument(doc.get(), nullptr, tag);
          }
        }
        else if (splitLayers)
        {
          for (doc::Layer* layer : sprite->layers())
            if (layer->isVisible())
              exporter.addDocument(doc.get(), layer, nullptr);
        }
        else
        {
          exporter.addDocument(doc.get(), nullptr, nullptr);
        }

        const std::string pngPath = std::string(argv[2]) + ".sheet.png";
        const std::string jsonPath = std::string(argv[2]) + ".sheet.json";
        exporter.setTextureFilename(pngPath);
        exporter.setDataFilename(jsonPath);

        std::unique_ptr<app::Document> sheetDoc(exporter.exportSheet());
        const int sheetW = sheetDoc && sheetDoc->sprite() ? sheetDoc->sprite()->width() : 0;
        const int sheetH = sheetDoc && sheetDoc->sprite() ? sheetDoc->sprite()->height() : 0;
        if (sheetDoc)
          sheetDoc->close();

        std::ifstream pfs(pngPath, std::ios::binary | std::ios::ate);
        const std::streamsize psz = pfs.tellg();
        if (psz <= 0 || psz > 30 * 1024 * 1024)
        {
          pfs.close();
          std::remove(pngPath.c_str());
          std::remove(jsonPath.c_str());
          throw std::runtime_error("Exported sprite sheet PNG missing or exceeds 30 MiB");
        }
        pfs.seekg(0, std::ios::beg);
        base::buffer pngRaw(static_cast<size_t>(psz));
        pfs.read(reinterpret_cast<char*>(pngRaw.data()), psz);
        pfs.close();

        std::ifstream jfs(jsonPath, std::ios::binary);
        std::string dataJson((std::istreambuf_iterator<char>(jfs)), std::istreambuf_iterator<char>());
        jfs.close();

        std::remove(pngPath.c_str());
        std::remove(jsonPath.c_str());

        std::string pngB64;
        base::encode_base64(pngRaw, pngB64);
        out << R"({"width":)" << sheetW << R"(,"height":)" << sheetH << R"(,"byteLength":)" << pngRaw.size()
            << R"(,"pngBase64":")" << pngB64 << R"(","dataJson":")" << app::escapeWorkshopJsonString(dataJson)
            << "\"}";
      }
      else if (op == "export")
      {
        std::string fmt;
        int layerIdx = -1;
        if (!(in >> fmt))
          throw std::runtime_error("Expected export format");
        in >> layerIdx;

        std::string ext, mime;
        if (fmt == "psd")
        {
          ext = ".psd";
          mime = "image/vnd.adobe.photoshop";
        }
        else if (fmt == "svg")
        {
          ext = ".svg";
          mime = "image/svg+xml";
        }
        else if (fmt == "css")
        {
          ext = ".css";
          mime = "text/css";
        }
        else if (fmt == "aseprite")
        {
          ext = ".aseprite";
          mime = "application/octet-stream";
        }
        else if (fmt == "tileset-png")
        {
          ext = ".png";
          mime = "image/png";
        }
        else
          throw std::runtime_error("Unsupported export format: " + fmt);

        const std::string tempPath = std::string(argv[2]) + ".export" + ext;
        int tileW = 0, tileH = 0, tileCount = 0;
        if (fmt == "tileset-png")
        {
          doc::Tileset* ts = nullptr;
          if (layerIdx >= 0)
          {
            auto* l = dynamic_cast<doc::LayerTilemap*>(sprite->indexToLayer(doc::LayerIndex(layerIdx)));
            if (!l)
              throw std::runtime_error("Target layer is not a tilemap");
            ts = l->tileset();
          }
          else if (!sprite->tilesets().empty())
          {
            ts = sprite->tilesets().front().get();
          }
          if (!ts)
            throw std::runtime_error("No tileset available to export");
          auto sheet = ts->exportSheet();
          if (!sheet)
            throw std::runtime_error("Tileset is empty");
          tileW = ts->tileWidth;
          tileH = ts->tileHeight;
          tileCount = int(ts->tiles.size());
          WorkerContext expCtx;
          std::unique_ptr<app::Document> tmpDoc(static_cast<app::Document*>(
              expCtx.documents().add(sheet->width(), sheet->height(), static_cast<doc::ColorMode>(sprite->pixelFormat()))));
          if (sprite->pixelFormat() == doc::IMAGE_INDEXED)
            tmpDoc->sprite()->setPalette(*sprite->palette(0), true);
          doc::copy_image(tmpDoc->sprite()->layer(0)->cel(0)->image(), sheet.get());
          tmpDoc->setFilename(tempPath);
          const int rc = app::save_document(&expCtx, tmpDoc.get());
          tmpDoc->close();
          if (rc != 0)
          {
            std::remove(tempPath.c_str());
            throw std::runtime_error("Failed to export tileset PNG");
          }
        }
        else
        {
          const std::string prevName = doc->filename();
          doc->setFilename(tempPath);
          const int rc = app::save_document(&ctx, doc.get());
          doc->setFilename(prevName);
          if (rc != 0)
          {
            std::remove(tempPath.c_str());
            throw std::runtime_error("Export failed for format: " + fmt);
          }
        }

        std::ifstream ifs(tempPath, std::ios::binary | std::ios::ate);
        const std::streamsize sz = ifs.tellg();
        if (sz < 0 || sz > 30 * 1024 * 1024)
        {
          ifs.close();
          std::remove(tempPath.c_str());
          throw std::runtime_error("Exported file exceeds 30 MiB limit");
        }
        ifs.seekg(0, std::ios::beg);
        base::buffer raw(static_cast<size_t>(sz));
        if (sz > 0 && !ifs.read(reinterpret_cast<char*>(raw.data()), sz))
        {
          ifs.close();
          std::remove(tempPath.c_str());
          throw std::runtime_error("Failed to read exported file");
        }
        ifs.close();
        std::remove(tempPath.c_str());

        std::string b64;
        base::encode_base64(raw, b64);
        out << R"({"format":")" << fmt << R"(","mimeType":")" << mime << R"(","extension":")" << ext
            << R"(","byteLength":)" << raw.size() << R"(,"bytesBase64":")" << b64 << "\"";
        if (fmt == "tileset-png")
          out << R"(,"tileWidth":)" << tileW << R"(,"tileHeight":)" << tileH << R"(,"tileCount":)" << tileCount;
        out << "}";
      }
      else if (op == "save")
      {
        doc->setFilename(argv[2]);
        if (app::save_document(&ctx, doc.get()))
          throw std::runtime_error("Checkpoint failed");
        WorkerContext check;
        std::unique_ptr<app::Document> copy(app::load_document(&check, argv[2], true));
        if (!copy)
          throw std::runtime_error("Cannot reopen checkpoint");
        const bool same = equivalent(sprite, copy->sprite());
        copy->close();
        if (!same)
          throw std::runtime_error("Layer, metadata, palette or pixel mismatch after export");
        out << "true";
      }
      else if (op == "paint")
      {
        std::string body;
        std::getline(in, body);
        std::replace(body.begin(), body.end(), '|', '\n');
        std::istringstream stream(body);
        auto result = engine.paint(app::readPaintRequest(stream), true);
        out << "[";
        bool first = true;
        for (auto& batch : result.before)
          for (auto p : batch.pixels)
          {
            if (!first)
              out << ",";
            first = false;
            out << "[" << batch.layerIndex << "," << p.x << "," << p.y << "," << p.color << "]";
          }
        out << "]";
      }
      else if (op == "inspect")
      {
        std::string scope;
        in >> scope;
        const auto [data, bytes] = engine.inspect(sprite, nullptr, 0, in, scope);
        if (bytes.size() > 30u * 1024u * 1024u)
          throw std::runtime_error("Inspect response exceeds 30 MiB binary limit");
        constexpr char hex[] = "0123456789abcdef";
        out << R"({"data":)" << data << R"(,"bytes":")";
        for (const auto byte : bytes)
          out << hex[byte >> 4] << hex[byte & 15];
        out << "\"}";
      }
      else if (op == "render" || op == "render-rgba")
      {
        int frame;
        if (!(in >> frame) || frame < 0 || frame >= sprite->totalFrames())
          throw std::runtime_error("Invalid frame");
        const auto size = int64_t(sprite->width()) * sprite->height() * 4;
        if (op == "render-rgba" && size > 64 * 1024 * 1024)
          throw std::runtime_error("Render exceeds 64 MiB");
        if (op == "render" && size > 30 * 1024 * 1024)
          throw std::runtime_error("Hex render exceeds 30 MiB; use render-rgba");
        std::unique_ptr<doc::Image> image(doc::Image::create(doc::IMAGE_RGB, sprite->width(), sprite->height()));
        image->clear(0);
        render::Render().renderSprite(image.get(), sprite, frame, gfx::Clip(sprite->bounds()), render::Zoom(1, 1));
        if (op == "render-rgba")
        {
          // The length line is followed by exactly that many raw bytes.
          // Skip row padding and never delimit image data with newlines.
          std::cout << "{\"result\":" << size << "}\n";
          for (int y = 0; y < image->height(); ++y)
            std::cout.write(reinterpret_cast<const char*>(image->getPixelAddress(0, y)), image->width() * 4);
          std::cout.flush();
          continue;
        }
        constexpr char digits[] = "0123456789abcdef";
        out << '"';
        for (int y = 0; y < image->height(); ++y)
        {
          const auto* bytes = reinterpret_cast<const unsigned char*>(image->getPixelAddress(0, y));
          for (int i = 0; i < image->width() * 4; ++i)
            out << digits[bytes[i] >> 4] << digits[bytes[i] & 15];
        }
        out << '"';
      }
      else
        throw std::runtime_error("Unknown operation");
      std::cout << "{\"result\":" << out.str() << "}" << std::endl;
    }
    catch (const std::exception& e)
    {
      std::cout << "{\"error\":\"" << app::escapeWorkshopJsonString(e.what()) << "\"}" << std::endl;
    }
  }
  doc->close();
  return 0;
}
