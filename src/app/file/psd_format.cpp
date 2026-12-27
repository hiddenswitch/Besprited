// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "app/document.h"
#include "app/file/file.h"
#include "app/file/file_format.h"
#include "base/file_handle.h"
#include "doc/blend_mode.h"
#include "doc/cel.h"
#include "doc/image.h"
#include "doc/layer.h"
#include "doc/palette.h"
#include "doc/primitives.h"
#include "doc/sprite.h"
#include "render/render.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace app
{
namespace
{
// Big-endian binary reader/writer helpers for PSD format
struct BeReader
{
  const uint8_t* data;
  size_t size;
  size_t pos = 0;

  bool canRead(size_t n) const { return n <= size && pos <= size - n; }
  uint8_t u8()
  {
    if (!canRead(1))
      return 0;
    return data[pos++];
  }
  uint16_t u16()
  {
    if (!canRead(2))
      return 0;
    const uint16_t v = (uint16_t(data[pos]) << 8) | uint16_t(data[pos + 1]);
    pos += 2;
    return v;
  }
  int16_t i16() { return static_cast<int16_t>(u16()); }
  uint32_t u32()
  {
    if (!canRead(4))
      return 0;
    const uint32_t v = (uint32_t(data[pos]) << 24) | (uint32_t(data[pos + 1]) << 16) |
                       (uint32_t(data[pos + 2]) << 8) | uint32_t(data[pos + 3]);
    pos += 4;
    return v;
  }
  int32_t i32() { return static_cast<int32_t>(u32()); }
  std::string str(size_t n)
  {
    if (!canRead(n))
      return {};
    std::string s(reinterpret_cast<const char*>(data + pos), n);
    pos += n;
    return s;
  }
  void skip(size_t n) { pos = std::min(size, pos + n); }
};

struct BeWriter
{
  std::vector<uint8_t> buf;

  void u8(uint8_t v) { buf.push_back(v); }
  void u16(uint16_t v)
  {
    buf.push_back(uint8_t((v >> 8) & 0xff));
    buf.push_back(uint8_t(v & 0xff));
  }
  void i16(int16_t v) { u16(static_cast<uint16_t>(v)); }
  void u32(uint32_t v)
  {
    buf.push_back(uint8_t((v >> 24) & 0xff));
    buf.push_back(uint8_t((v >> 16) & 0xff));
    buf.push_back(uint8_t((v >> 8) & 0xff));
    buf.push_back(uint8_t(v & 0xff));
  }
  void i32(int32_t v) { u32(static_cast<uint32_t>(v)); }
  void bytes(const void* p, size_t n)
  {
    const auto* b = static_cast<const uint8_t*>(p);
    buf.insert(buf.end(), b, b + n);
  }
  void str(const char* s, size_t n) { bytes(s, n); }
  void patchU32(size_t offset, uint32_t v)
  {
    buf[offset] = uint8_t((v >> 24) & 0xff);
    buf[offset + 1] = uint8_t((v >> 16) & 0xff);
    buf[offset + 2] = uint8_t((v >> 8) & 0xff);
    buf[offset + 3] = uint8_t(v & 0xff);
  }
};

std::vector<uint8_t> packBitsEncodeRow(const uint8_t* row, size_t len)
{
  std::vector<uint8_t> out;
  size_t i = 0;
  while (i < len)
  {
    // Check for run of >= 3 identical bytes
    size_t run = 1;
    while (i + run < len && run < 128 && row[i + run] == row[i])
      ++run;
    if (run >= 3)
    {
      out.push_back(static_cast<uint8_t>(257 - run));
      out.push_back(row[i]);
      i += run;
    }
    else
    {
      size_t litStart = i;
      size_t lit = 0;
      while (i < len && lit < 128)
      {
        size_t nextRun = 1;
        while (i + nextRun < len && nextRun < 3 && row[i + nextRun] == row[i])
          ++nextRun;
        if (nextRun >= 3 && lit > 0)
          break;
        ++i;
        ++lit;
      }
      out.push_back(static_cast<uint8_t>(lit - 1));
      out.insert(out.end(), row + litStart, row + litStart + lit);
    }
  }
  return out;
}

bool packBitsDecodeRow(const uint8_t* src, size_t srcLen, uint8_t* dst, size_t dstLen)
{
  size_t si = 0, di = 0;
  while (si < srcLen && di < dstLen)
  {
    const int8_t hdr = static_cast<int8_t>(src[si++]);
    if (hdr >= 0)
    {
      const size_t count = static_cast<size_t>(hdr) + 1;
      if (si + count > srcLen || di + count > dstLen)
        return false;
      std::memcpy(dst + di, src + si, count);
      si += count;
      di += count;
    }
    else if (hdr != -128)
    {
      const size_t count = static_cast<size_t>(1 - hdr);
      if (si >= srcLen || di + count > dstLen)
        return false;
      std::memset(dst + di, src[si++], count);
      di += count;
    }
  }
  return di == dstLen;
}

const char* blendModeToPsdKey(doc::BlendMode bm)
{
  switch (bm)
  {
  case doc::BlendMode::MULTIPLY:
    return "mul ";
  case doc::BlendMode::SCREEN:
    return "scrn";
  case doc::BlendMode::OVERLAY:
    return "over";
  case doc::BlendMode::DARKEN:
    return "dark";
  case doc::BlendMode::LIGHTEN:
    return "lite";
  case doc::BlendMode::COLOR_DODGE:
    return "div ";
  case doc::BlendMode::COLOR_BURN:
    return "idiv";
  case doc::BlendMode::HARD_LIGHT:
    return "hLit";
  case doc::BlendMode::SOFT_LIGHT:
    return "sLit";
  case doc::BlendMode::DIFFERENCE:
    return "diff";
  case doc::BlendMode::EXCLUSION:
    return "smud";
  case doc::BlendMode::HSL_HUE:
    return "hue ";
  case doc::BlendMode::HSL_SATURATION:
    return "sat ";
  case doc::BlendMode::HSL_COLOR:
    return "colr";
  case doc::BlendMode::HSL_LUMINOSITY:
    return "lum ";
  case doc::BlendMode::ADD:
    return "lddg";
  case doc::BlendMode::SUBTRACT:
    return "fsub";
  default:
    return "norm";
  }
}

doc::BlendMode psdKeyToBlendMode(const std::string& key)
{
  if (key == "mul ")
    return doc::BlendMode::MULTIPLY;
  if (key == "scrn")
    return doc::BlendMode::SCREEN;
  if (key == "over")
    return doc::BlendMode::OVERLAY;
  if (key == "dark")
    return doc::BlendMode::DARKEN;
  if (key == "lite")
    return doc::BlendMode::LIGHTEN;
  if (key == "div ")
    return doc::BlendMode::COLOR_DODGE;
  if (key == "idiv")
    return doc::BlendMode::COLOR_BURN;
  if (key == "hLit")
    return doc::BlendMode::HARD_LIGHT;
  if (key == "sLit")
    return doc::BlendMode::SOFT_LIGHT;
  if (key == "diff")
    return doc::BlendMode::DIFFERENCE;
  if (key == "smud")
    return doc::BlendMode::EXCLUSION;
  if (key == "hue ")
    return doc::BlendMode::HSL_HUE;
  if (key == "sat ")
    return doc::BlendMode::HSL_SATURATION;
  if (key == "colr")
    return doc::BlendMode::HSL_COLOR;
  if (key == "lum ")
    return doc::BlendMode::HSL_LUMINOSITY;
  if (key == "lddg")
    return doc::BlendMode::ADD;
  if (key == "fsub")
    return doc::BlendMode::SUBTRACT;
  return doc::BlendMode::NORMAL;
}

bool decodeChannelData(BeReader& r, size_t dataLen, int w, int h, std::vector<uint8_t>& out)
{
  const size_t total = size_t(w) * size_t(h);
  out.assign(total, 0);
  if (total == 0)
  {
    r.skip(dataLen);
    return true;
  }
  if (dataLen < 2 || !r.canRead(dataLen))
    return false;
  const size_t endPos = r.pos + dataLen;
  const uint16_t compression = r.u16();
  if (compression == 0)
  {
    if (!r.canRead(total))
      return false;
    std::memcpy(out.data(), r.data + r.pos, total);
    r.pos = endPos;
    return true;
  }
  if (compression == 1)
  {
    std::vector<uint16_t> rowLens(size_t(h), 0);
    for (int y = 0; y < h; ++y)
      rowLens[size_t(y)] = r.u16();
    for (int y = 0; y < h; ++y)
    {
      const uint16_t rl = rowLens[size_t(y)];
      if (!r.canRead(rl))
        return false;
      if (!packBitsDecodeRow(r.data + r.pos, rl, out.data() + size_t(y) * size_t(w), size_t(w)))
        return false;
      r.pos += rl;
    }
    r.pos = endPos;
    return true;
  }
  r.pos = endPos;
  return false;
}

void writePackBitsChannel(BeWriter& w, const std::vector<uint8_t>& plane, int width, int height)
{
  w.u16(1); // Compression = RLE PackBits
  std::vector<std::vector<uint8_t>> rows;
  rows.reserve(size_t(height));
  for (int y = 0; y < height; ++y)
    rows.push_back(packBitsEncodeRow(plane.data() + size_t(y) * size_t(width), size_t(width)));
  for (const auto& r : rows)
    w.u16(static_cast<uint16_t>(r.size()));
  for (const auto& r : rows)
    w.bytes(r.data(), r.size());
}

struct PsdLayerRecord
{
  int32_t top = 0, left = 0, bottom = 0, right = 0;
  std::vector<std::pair<int16_t, uint32_t>> channels; // (channelId, byteLen)
  doc::BlendMode blendMode = doc::BlendMode::NORMAL;
  uint8_t opacity = 255;
  bool visible = true;
  std::string name;
};
} // namespace

class PsdFormat : public FileFormat
{
  const char* onGetName() const override { return "psd"; }
  const char* onGetExtensions() const override { return "psd"; }
  int onGetFlags() const override
  {
    return FILE_SUPPORT_LOAD | FILE_SUPPORT_SAVE | FILE_SUPPORT_RGB | FILE_SUPPORT_RGBA | FILE_SUPPORT_GRAY |
           FILE_SUPPORT_GRAYA | FILE_SUPPORT_INDEXED | FILE_SUPPORT_LAYERS;
  }

  bool onLoad(FileOp* fop) override;
  bool onSave(FileOp* fop) override;
};

static FileFormat::Regular<PsdFormat> ff{"psd"};

bool PsdFormat::onLoad(FileOp* fop)
{
  base::FileHandle handle(base::open_file_with_exception(fop->filename(), "rb"));
  FILE* f = handle.get();
  if (fseek(f, 0, SEEK_END) != 0)
  {
    fop->setError("Failed to seek PSD file\n");
    return false;
  }
  const long fileSize = ftell(f);
  if (fileSize < 26 || fseek(f, 0, SEEK_SET) != 0)
  {
    fop->setError("Invalid PSD file size\n");
    return false;
  }
  std::vector<uint8_t> raw(static_cast<size_t>(fileSize));
  if (fread(raw.data(), 1, raw.size(), f) != raw.size())
  {
    fop->setError("Failed to read PSD file\n");
    return false;
  }

  BeReader r{raw.data(), raw.size(), 0};
  if (r.str(4) != "8BPS")
  {
    fop->setError("Invalid PSD signature\n");
    return false;
  }
  const uint16_t version = r.u16();
  if (version != 1)
  {
    fop->setError("Only PSD version 1 is supported\n");
    return false;
  }
  r.skip(6); // reserved
  const uint16_t channels = r.u16();
  const uint32_t height = r.u32();
  const uint32_t width = r.u32();
  const uint16_t depth = r.u16();
  const uint16_t colorMode = r.u16();

  if (width == 0 || height == 0 || width > kMaxFileImageDimension || height > kMaxFileImageDimension || depth != 8)
  {
    fop->setError("Unsupported PSD dimensions or bit depth (only 8-bit supported)\n");
    return false;
  }

  doc::PixelFormat fmt = doc::IMAGE_RGB;
  if (colorMode == 1)
    fmt = doc::IMAGE_GRAYSCALE;
  else if (colorMode == 2)
    fmt = doc::IMAGE_INDEXED;
  else if (colorMode == 3)
    fmt = doc::IMAGE_RGB;
  else
  {
    fop->setError("Unsupported PSD color mode (supported: Grayscale, Indexed, RGB)\n");
    return false;
  }

  auto sprite = std::make_unique<doc::Sprite>(fmt, int(width), int(height), 256);

  // Section 2: Color Mode Data (768-byte RGB planar palette for Indexed)
  const uint32_t colorDataLen = r.u32();
  if (!r.canRead(colorDataLen))
    return false;
  if (colorMode == 2 && colorDataLen >= 768)
  {
    auto pal = doc::Palette::create(256);
    for (int i = 0; i < 256; ++i)
    {
      const uint8_t cr = r.data[r.pos + size_t(i)];
      const uint8_t cg = r.data[r.pos + 256u + size_t(i)];
      const uint8_t cb = r.data[r.pos + 512u + size_t(i)];
      pal->setEntry(i, doc::rgba(cr, cg, cb, 255));
    }
    sprite->setPalette(*pal, true);
  }
  r.skip(colorDataLen);

  // Section 3: Image Resources (skip)
  const uint32_t resourcesLen = r.u32();
  if (!r.canRead(resourcesLen))
    return false;
  r.skip(resourcesLen);

  // Section 4: Layer and Mask Information
  const uint32_t layerMaskLen = r.u32();
  if (!r.canRead(layerMaskLen))
    return false;
  const size_t layerMaskEnd = r.pos + layerMaskLen;
  bool loadedLayers = false;

  if (layerMaskLen >= 8 && fmt != doc::IMAGE_INDEXED)
  {
    const uint32_t layerInfoLen = r.u32();
    if (layerInfoLen >= 2 && r.pos + layerInfoLen <= layerMaskEnd)
    {
      const int16_t rawCount = r.i16();
      const int layerCount = std::abs(int(rawCount));
      std::vector<PsdLayerRecord> records;
      records.reserve(size_t(layerCount));
      for (int i = 0; i < layerCount; ++i)
      {
        PsdLayerRecord rec;
        rec.top = r.i32();
        rec.left = r.i32();
        rec.bottom = r.i32();
        rec.right = r.i32();
        const uint16_t numCh = r.u16();
        for (uint16_t c = 0; c < numCh; ++c)
        {
          const int16_t chId = r.i16();
          const uint32_t chLen = r.u32();
          rec.channels.emplace_back(chId, chLen);
        }
        const std::string sig = r.str(4); // "8BIM"
        (void)sig;
        rec.blendMode = psdKeyToBlendMode(r.str(4));
        rec.opacity = r.u8();
        r.u8(); // clipping
        const uint8_t flags = r.u8();
        rec.visible = ((flags & 2u) == 0);
        r.u8(); // filler
        const uint32_t extraLen = r.u32();
        const size_t extraEnd = r.pos + extraLen;
        if (r.canRead(4))
        {
          const uint32_t maskLen = r.u32();
          r.skip(maskLen);
        }
        if (r.canRead(4))
        {
          const uint32_t rangesLen = r.u32();
          r.skip(rangesLen);
        }
        if (r.pos < extraEnd)
        {
          const uint8_t nameLen = r.u8();
          rec.name = r.str(nameLen);
        }
        r.pos = std::min(extraEnd, layerMaskEnd);
        records.push_back(std::move(rec));
      }

      for (const auto& rec : records)
      {
        const int lw = std::max(0, rec.right - rec.left);
        const int lh = std::max(0, rec.bottom - rec.top);
        std::vector<uint8_t> chR, chG, chB, chA;
        for (const auto& [chId, chLen] : rec.channels)
        {
          std::vector<uint8_t> plane;
          if (!decodeChannelData(r, chLen, lw, lh, plane))
          {
            fop->setError("Failed to decode PSD layer channel\n");
            return false;
          }
          if (chId == -1)
            chA = std::move(plane);
          else if (chId == 0)
            chR = std::move(plane);
          else if (chId == 1)
            chG = std::move(plane);
          else if (chId == 2)
            chB = std::move(plane);
        }

        auto* layer = new doc::LayerImage(sprite.get());
        layer->setName(rec.name.empty() ? "Layer" : rec.name);
        layer->setOpacity(rec.opacity);
        layer->setVisible(rec.visible);
        layer->setBlendMode(rec.blendMode);
        sprite->folder()->addLayer(layer);

        if (lw > 0 && lh > 0)
        {
          doc::ImageRef img(doc::Image::create(fmt, lw, lh));
          img->clear(0);
          for (int y = 0; y < lh; ++y)
          {
            for (int x = 0; x < lw; ++x)
            {
              const size_t idx = size_t(y) * size_t(lw) + size_t(x);
              const uint8_t a = chA.empty() ? 255 : chA[idx];
              if (fmt == doc::IMAGE_RGB)
              {
                const uint8_t cr = chR.empty() ? 0 : chR[idx];
                const uint8_t cg = chG.empty() ? 0 : chG[idx];
                const uint8_t cb = chB.empty() ? 0 : chB[idx];
                doc::put_pixel(img.get(), x, y, doc::rgba(cr, cg, cb, a));
              }
              else if (fmt == doc::IMAGE_GRAYSCALE)
              {
                const uint8_t v = chR.empty() ? 0 : chR[idx];
                doc::put_pixel(img.get(), x, y, doc::graya(v, a));
              }
            }
          }
          auto cel = std::make_shared<doc::Cel>(0, img);
          cel->setPosition(rec.left, rec.top);
          layer->addCel(cel);
        }
      }
      loadedLayers = !records.empty();
    }
  }
  r.pos = layerMaskEnd;

  // Section 5: Merged Image Data (used when no layers exist or for Indexed mode)
  if (!loadedLayers)
  {
    if (!r.canRead(2))
    {
      fop->setError("Missing PSD image data section\n");
      return false;
    }
    const uint16_t compression = r.u16();
    const size_t planePixels = size_t(width) * size_t(height);
    std::vector<std::vector<uint8_t>> planes(channels, std::vector<uint8_t>(planePixels, 0));

    if (compression == 0)
    {
      for (uint16_t c = 0; c < channels; ++c)
      {
        if (!r.canRead(planePixels))
          return false;
        std::memcpy(planes[c].data(), r.data + r.pos, planePixels);
        r.pos += planePixels;
      }
    }
    else if (compression == 1)
    {
      std::vector<uint16_t> rowLens(size_t(channels) * size_t(height), 0);
      for (size_t i = 0; i < rowLens.size(); ++i)
        rowLens[i] = r.u16();
      for (uint16_t c = 0; c < channels; ++c)
      {
        for (uint32_t y = 0; y < height; ++y)
        {
          const uint16_t rl = rowLens[size_t(c) * size_t(height) + size_t(y)];
          if (!r.canRead(rl))
            return false;
          if (!packBitsDecodeRow(r.data + r.pos, rl, planes[c].data() + size_t(y) * size_t(width), size_t(width)))
            return false;
          r.pos += rl;
        }
      }
    }
    else
    {
      fop->setError("Unsupported PSD compression method\n");
      return false;
    }

    auto* layer = new doc::LayerImage(sprite.get());
    layer->setName("Background");
    sprite->folder()->addLayer(layer);
    doc::ImageRef img(doc::Image::create(fmt, int(width), int(height)));
    img->clear(0);
    for (uint32_t y = 0; y < height; ++y)
    {
      for (uint32_t x = 0; x < width; ++x)
      {
        const size_t idx = size_t(y) * size_t(width) + size_t(x);
        if (fmt == doc::IMAGE_RGB)
        {
          const uint8_t cr = channels > 0 ? planes[0][idx] : 0;
          const uint8_t cg = channels > 1 ? planes[1][idx] : 0;
          const uint8_t cb = channels > 2 ? planes[2][idx] : 0;
          const uint8_t ca = channels > 3 ? planes[3][idx] : 255;
          doc::put_pixel(img.get(), int(x), int(y), doc::rgba(cr, cg, cb, ca));
        }
        else if (fmt == doc::IMAGE_GRAYSCALE)
        {
          const uint8_t v = channels > 0 ? planes[0][idx] : 0;
          const uint8_t a = channels > 1 ? planes[1][idx] : 255;
          doc::put_pixel(img.get(), int(x), int(y), doc::graya(v, a));
        }
        else
        {
          doc::put_pixel(img.get(), int(x), int(y), planes[0][idx]);
        }
      }
    }
    layer->addCel(std::make_shared<doc::Cel>(0, img));
  }

  fop->createDocument(sprite.release());
  return true;
}

bool PsdFormat::onSave(FileOp* fop)
{
  const doc::Sprite* sprite = fop->document()->sprite();
  if (!sprite)
    return false;

  const int w = sprite->width();
  const int h = sprite->height();
  const doc::PixelFormat fmt = sprite->pixelFormat();
  const uint16_t colorMode = (fmt == doc::IMAGE_GRAYSCALE) ? 1 : (fmt == doc::IMAGE_INDEXED) ? 2 : 3;
  const uint16_t mergedChannels = (fmt == doc::IMAGE_RGB) ? 4 : (fmt == doc::IMAGE_GRAYSCALE) ? 2 : 1;

  BeWriter out;
  // Section 1: Header (26 bytes)
  out.str("8BPS", 4);
  out.u16(1); // version
  for (int i = 0; i < 6; ++i)
    out.u8(0);
  out.u16(mergedChannels);
  out.u32(static_cast<uint32_t>(h));
  out.u32(static_cast<uint32_t>(w));
  out.u16(8); // 8 bits per channel
  out.u16(colorMode);

  // Section 2: Color Mode Data
  if (fmt == doc::IMAGE_INDEXED)
  {
    out.u32(768);
    const doc::Palette* pal = sprite->palette(0);
    for (int ch = 0; ch < 3; ++ch)
    {
      for (int i = 0; i < 256; ++i)
      {
        const doc::color_t c = (pal && i < pal->size()) ? pal->entry(i) : doc::rgba(0, 0, 0, 255);
        out.u8(ch == 0 ? doc::rgba_getr(c) : ch == 1 ? doc::rgba_getg(c) : doc::rgba_getb(c));
      }
    }
  }
  else
  {
    out.u32(0);
  }

  // Section 3: Image Resources (empty)
  out.u32(0);

  // Section 4: Layer and Mask Information (for RGB / Grayscale sprites)
  std::vector<doc::Layer*> imgLayers;
  if (fmt != doc::IMAGE_INDEXED)
    sprite->allImageLayers(imgLayers);

  if (!imgLayers.empty())
  {
    BeWriter layerInfo;
    layerInfo.i16(static_cast<int16_t>(imgLayers.size()));

    struct EncodedLayer
    {
      std::vector<std::pair<int16_t, std::vector<uint8_t>>> channelData;
    };
    std::vector<EncodedLayer> encoded;
    encoded.reserve(imgLayers.size());

    for (doc::Layer* l : imgLayers)
    {
      auto* imgLayer = static_cast<doc::LayerImage*>(l);
      auto cel = imgLayer->cel(0);
      const doc::Image* img = cel ? cel->image() : nullptr;
      const int lx = cel ? cel->x() : 0;
      const int ly = cel ? cel->y() : 0;
      const int lw = img ? img->width() : 0;
      const int lh = img ? img->height() : 0;

      EncodedLayer el;
      const size_t n = size_t(lw) * size_t(lh);
      if (fmt == doc::IMAGE_RGB)
      {
        std::vector<uint8_t> chA(n, 0), chR(n, 0), chG(n, 0), chB(n, 0);
        if (img)
        {
          for (int y = 0; y < lh; ++y)
            for (int x = 0; x < lw; ++x)
            {
              const doc::color_t c = doc::get_pixel(img, x, y);
              const size_t idx = size_t(y) * size_t(lw) + size_t(x);
              chR[idx] = doc::rgba_getr(c);
              chG[idx] = doc::rgba_getg(c);
              chB[idx] = doc::rgba_getb(c);
              chA[idx] = doc::rgba_geta(c);
            }
        }
        auto encodePlane = [&](int16_t id, const std::vector<uint8_t>& plane)
        {
          BeWriter cw;
          writePackBitsChannel(cw, plane, lw, lh);
          el.channelData.emplace_back(id, std::move(cw.buf));
        };
        encodePlane(-1, chA);
        encodePlane(0, chR);
        encodePlane(1, chG);
        encodePlane(2, chB);
      }
      else
      {
        std::vector<uint8_t> chA(n, 0), chV(n, 0);
        if (img)
        {
          for (int y = 0; y < lh; ++y)
            for (int x = 0; x < lw; ++x)
            {
              const doc::color_t c = doc::get_pixel(img, x, y);
              const size_t idx = size_t(y) * size_t(lw) + size_t(x);
              chV[idx] = doc::graya_getv(c);
              chA[idx] = doc::graya_geta(c);
            }
        }
        auto encodePlane = [&](int16_t id, const std::vector<uint8_t>& plane)
        {
          BeWriter cw;
          writePackBitsChannel(cw, plane, lw, lh);
          el.channelData.emplace_back(id, std::move(cw.buf));
        };
        encodePlane(-1, chA);
        encodePlane(0, chV);
      }

      layerInfo.i32(ly);
      layerInfo.i32(lx);
      layerInfo.i32(ly + lh);
      layerInfo.i32(lx + lw);
      layerInfo.u16(static_cast<uint16_t>(el.channelData.size()));
      for (const auto& [chId, bytes] : el.channelData)
      {
        layerInfo.i16(chId);
        layerInfo.u32(static_cast<uint32_t>(bytes.size()));
      }
      layerInfo.str("8BIM", 4);
      layerInfo.str(blendModeToPsdKey(imgLayer->blendMode()), 4);
      layerInfo.u8(static_cast<uint8_t>(std::clamp(imgLayer->opacity(), 0, 255)));
      layerInfo.u8(0); // clipping
      layerInfo.u8(imgLayer->isVisible() ? 0u : 2u);
      layerInfo.u8(0); // filler

      // Extra data: mask(0) + blending ranges(0) + Pascal name padded to 4-byte multiple
      std::string nm = imgLayer->name();
      if (nm.size() > 255)
        nm.resize(255);
      const size_t pascalLen = 1 + nm.size();
      const size_t paddedPascal = (pascalLen + 3u) & ~size_t(3u);
      layerInfo.u32(static_cast<uint32_t>(4 + 4 + paddedPascal));
      layerInfo.u32(0); // layer mask data len
      layerInfo.u32(0); // layer blending ranges len
      layerInfo.u8(static_cast<uint8_t>(nm.size()));
      layerInfo.bytes(nm.data(), nm.size());
      for (size_t p = pascalLen; p < paddedPascal; ++p)
        layerInfo.u8(0);

      encoded.push_back(std::move(el));
    }

    for (const auto& el : encoded)
      for (const auto& [chId, bytes] : el.channelData)
      {
        (void)chId;
        layerInfo.bytes(bytes.data(), bytes.size());
      }

    // Pad layerInfo to even byte count per PSD spec
    if (layerInfo.buf.size() & 1u)
      layerInfo.u8(0);

    out.u32(static_cast<uint32_t>(4 + layerInfo.buf.size() + 4)); // Layer & Mask total len
    out.u32(static_cast<uint32_t>(layerInfo.buf.size()));          // Layer info len
    out.bytes(layerInfo.buf.data(), layerInfo.buf.size());
    out.u32(0); // Global layer mask info len
  }
  else
  {
    out.u32(0);
  }

  // Section 5: Merged Composite Image Data (PackBits RLE)
  doc::ImageRef comp(doc::Image::create(fmt, w, h));
  comp->clear(0);
  if (fmt == doc::IMAGE_INDEXED)
  {
    std::vector<doc::Layer*> visLayers;
    sprite->allVisibleImageLayers(visLayers);
    for (doc::Layer* l : visLayers)
    {
      if (auto cel = l->cel(0); cel && cel->image())
        doc::copy_image(comp.get(), cel->image(), cel->x(), cel->y());
    }
  }
  else
  {
    render::Render().renderSprite(comp.get(), sprite, 0);
  }

  const size_t n = size_t(w) * size_t(h);
  std::vector<std::vector<uint8_t>> planes(mergedChannels, std::vector<uint8_t>(n, 0));
  for (int y = 0; y < h; ++y)
  {
    for (int x = 0; x < w; ++x)
    {
      const doc::color_t c = doc::get_pixel(comp.get(), x, y);
      const size_t idx = size_t(y) * size_t(w) + size_t(x);
      if (fmt == doc::IMAGE_RGB)
      {
        planes[0][idx] = doc::rgba_getr(c);
        planes[1][idx] = doc::rgba_getg(c);
        planes[2][idx] = doc::rgba_getb(c);
        planes[3][idx] = doc::rgba_geta(c);
      }
      else if (fmt == doc::IMAGE_GRAYSCALE)
      {
        planes[0][idx] = doc::graya_getv(c);
        planes[1][idx] = doc::graya_geta(c);
      }
      else
      {
        planes[0][idx] = static_cast<uint8_t>(c & 0xff);
      }
    }
  }

  out.u16(1); // Compression = PackBits RLE
  std::vector<std::vector<uint8_t>> allRows;
  allRows.reserve(size_t(mergedChannels) * size_t(h));
  for (uint16_t c = 0; c < mergedChannels; ++c)
    for (int y = 0; y < h; ++y)
      allRows.push_back(packBitsEncodeRow(planes[c].data() + size_t(y) * size_t(w), size_t(w)));
  for (const auto& row : allRows)
    out.u16(static_cast<uint16_t>(row.size()));
  for (const auto& row : allRows)
    out.bytes(row.data(), row.size());

  base::FileHandle handle(base::open_file_with_exception(fop->filename(), "wb"));
  if (fwrite(out.buf.data(), 1, out.buf.size(), handle.get()) != out.buf.size())
  {
    fop->setError("Error writing PSD file\n");
    return false;
  }
  return true;
}

} // namespace app
