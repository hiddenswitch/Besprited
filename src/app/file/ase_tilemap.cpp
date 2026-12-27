// Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "app/file/ase_tilemap.h"

#include "app/file/ase_reader.h"
#include "app/file/file.h"
#include "base/cfile.h"
#include "base/exception.h"
#include "base/serialization.h"
#include "doc/doc.h"
#include "zlib.h"

namespace app
{

using namespace base;
using namespace doc;

namespace
{

constexpr uint32_t kTilesetHasExternal = 1;
constexpr uint32_t kTilesetHasTiles = 2;
constexpr uint32_t kTilesetZeroIsEmpty = 4;
// Empty tile in files without kTilesetZeroIsEmpty.
constexpr uint32_t kOldEmptyTile = 0xffffffff;
constexpr uint64_t kMaxTilesetPixels = uint64_t(kMaxFileImageDimension) * kMaxFileImageDimension;
// Deflate can't expand its input more than this.
constexpr size_t kMaxDeflateRatio = 1032;

int bytesPerPixel(PixelFormat format)
{
  return format == IMAGE_RGB ? 4 : (format == IMAGE_GRAYSCALE ? 2 : 1);
}

std::vector<uint8_t> readBytes(AseReader& f, size_t size)
{
  f.require(size);
  std::vector<uint8_t> bytes(size);
  f.read(bytes.data(), size);
  return bytes;
}

std::vector<uint8_t> deflateBuffer(const std::vector<uint8_t>& raw)
{
  uLongf cap = compressBound(uLong(raw.size()));
  std::vector<uint8_t> out(cap);
  if (compress2(out.data(), &cap, raw.data(), uLong(raw.size()), Z_DEFAULT_COMPRESSION) != Z_OK)
    throw base::Exception("Failed to compress ASE tilemap/tileset stream.");
  out.resize(cap);
  return out;
}

// Fails unless the stream holds exactly "size" bytes. A missing zlib trailer
// is tolerated, as in compressed cels.
std::vector<uint8_t> inflateExact(std::vector<uint8_t>& input, size_t size)
{
  if (size / kMaxDeflateRatio > input.size())
    throw base::Exception("Compressed ASE tile data is too short.");

  z_stream stream{};
  if (inflateInit(&stream) != Z_OK)
    throw base::Exception("Cannot initialize ASE tile decompression.");
  struct InflateGuard
  {
    z_stream* stream;
    ~InflateGuard() { inflateEnd(stream); }
  } guard{&stream};

  std::vector<uint8_t> output(size + 1);
  stream.next_in = input.data();
  stream.avail_in = static_cast<uInt>(input.size());
  stream.next_out = output.data();
  stream.avail_out = static_cast<uInt>(output.size());

  const int result = inflate(&stream, Z_FINISH);
  if ((result != Z_STREAM_END && result != Z_OK && result != Z_BUF_ERROR) || stream.total_out != size)
    throw base::Exception("Invalid compressed ASE tile data.");

  output.resize(size);
  return output;
}

color_t readColor(PixelFormat format, const uint8_t* p)
{
  switch (format)
  {
  case IMAGE_RGB:
    return rgba(p[0], p[1], p[2], p[3]);
  case IMAGE_GRAYSCALE:
    return graya(p[0], p[1]);
  default:
    return p[0];
  }
}

void writeColor(PixelFormat format, color_t c, uint8_t* p)
{
  switch (format)
  {
  case IMAGE_RGB:
    p[0] = uint8_t(rgba_getr(c));
    p[1] = uint8_t(rgba_getg(c));
    p[2] = uint8_t(rgba_getb(c));
    p[3] = uint8_t(rgba_geta(c));
    break;
  case IMAGE_GRAYSCALE:
    p[0] = uint8_t(graya_getv(c));
    p[1] = uint8_t(graya_geta(c));
    break;
  default:
    p[0] = uint8_t(c & 0xff);
    break;
  }
}

ImageRef createEmptyImage(const Sprite* sprite, int width, int height)
{
  ImageRef image(Image::create(sprite->pixelFormat(), width, height));
  image->setMaskColor(sprite->transparentColor());
  clear_image(image.get(), sprite->transparentColor());
  return image;
}

} // namespace

doc::Tileset* AseTilemaps::readTileset(AseReader& f, Sprite* sprite)
{
  auto ts = std::make_shared<doc::Tileset>();
  ts->id = f.dword();
  ts->flags = f.dword();
  const uint32_t tileCount = f.dword();
  ts->tileWidth = f.word();
  ts->tileHeight = f.word();
  ts->baseIndex = static_cast<int16_t>(f.word());
  f.skip(14); // Reserved bytes
  ts->name = f.string();

  if (ts->tileWidth == 0 || ts->tileHeight == 0 || ts->tileWidth > kMaxFileImageDimension ||
      ts->tileHeight > kMaxFileImageDimension)
    throw base::Exception("Invalid ASE tile size.");

  if (ts->flags & kTilesetHasExternal)
  {
    ts->externalFileId = f.dword();
    ts->externalTilesetId = f.dword();
  }

  if (ts->flags & kTilesetHasTiles)
  {
    const uint64_t tilePixels = uint64_t(ts->tileWidth) * ts->tileHeight;
    if (tileCount > (kMaxTilesetPixels - m_tilesetPixels) / tilePixels)
      throw base::Exception("ASE tilesets are too big.");

    const uint32_t length = f.dword();
    std::vector<uint8_t> compressed = readBytes(f, length);
    const PixelFormat format = sprite->pixelFormat();
    const int bpp = bytesPerPixel(format);
    const uint64_t totalPixels = tilePixels * tileCount;
    const std::vector<uint8_t> pixels = inflateExact(compressed, size_t(totalPixels * bpp));
    m_tilesetPixels += totalPixels;

    ts->tiles.reserve(tileCount);
    const size_t tileBytes = size_t(tilePixels) * bpp;
    for (uint32_t ti = 0; ti < tileCount; ++ti)
    {
      ImageRef img(Image::create(format, ts->tileWidth, ts->tileHeight));
      img->setMaskColor(sprite->transparentColor());
      const uint8_t* src = pixels.data() + size_t(ti) * tileBytes;
      for (int y = 0; y < ts->tileHeight; ++y)
        for (int x = 0; x < ts->tileWidth; ++x)
          img->putPixel(x, y, readColor(format, src + (size_t(y) * ts->tileWidth + x) * bpp));
      ts->tiles.push_back(std::move(img));
    }
  }

  doc::Tileset* ptr = ts.get();
  m_tilesets[ts->id] = ts;
  sprite->addTileset(std::move(ts));
  return ptr;
}

std::shared_ptr<Cel> AseTilemaps::readCel(AseReader& f, frame_t frame, uint32_t tilesetId, const Sprite* sprite)
{
  Tilemap tilemap;
  tilemap.tilesetId = tilesetId;
  tilemap.width = f.word();
  tilemap.height = f.word();
  const int bitsPerTile = f.word();
  tilemap.idMask = f.dword();
  tilemap.xFlipMask = f.dword();
  tilemap.yFlipMask = f.dword();
  tilemap.diagonalFlipMask = f.dword();
  f.skip(10);

  if (bitsPerTile != 32)
    throw base::Exception("Unsupported ASE tile size of %d bits.", bitsPerTile);
  if (tilemap.width == 0 || tilemap.height == 0 || tilemap.width > kMaxFileImageDimension ||
      tilemap.height > kMaxFileImageDimension)
    throw base::Exception("Invalid ASE tilemap size.");

  tilemap.compressed = readBytes(f, f.remaining());

  auto cel = std::make_shared<Cel>(frame, createEmptyImage(sprite, 1, 1));
  tilemap.targets.push_back(cel->dataRef());
  m_tilemapOfData[cel->data()] = m_tilemaps.size();
  m_tilemaps.push_back(std::move(tilemap));
  return cel;
}

void AseTilemaps::addCopy(const Cel* source, const Cel* copy)
{
  const auto it = m_tilemapOfData.find(source->data());
  if (it == m_tilemapOfData.end())
    return;

  const std::size_t index = it->second;
  m_tilemaps[index].targets.push_back(copy->dataRef());
  m_tilemapOfData[copy->data()] = index;
}

void AseTilemaps::rasterize(FileOp* fop, Sprite* sprite)
{
  for (Tilemap& tilemap : m_tilemaps)
  {
    if (fop->isStop())
      break;

    try
    {
      doc::TilemapData parsedData;
      const ImageRef image = render(fop, sprite, tilemap, &parsedData);
      if (!image)
        continue;

      for (std::size_t i = 0; i < tilemap.targets.size(); ++i)
      {
        ImageRef target = image;
        if (i > 0)
          target.reset(Image::createCopy(image.get()));
        tilemap.targets[i]->setImage(target);
        tilemap.targets[i]->setTilemapData(parsedData);
      }
    }
    catch (const std::exception& e)
    {
      fop->setError("Warning: %s\n", e.what());
    }
  }

  m_tilemaps.clear();
  m_tilemapOfData.clear();
}

ImageRef AseTilemaps::render(FileOp* fop, const Sprite* sprite, Tilemap& tilemap, doc::TilemapData* outData)
{
  const auto it = m_tilesets.find(tilemap.tilesetId);
  if (it == m_tilesets.end())
  {
    if (!m_warnedMissingTileset)
      fop->addWarning("Some tilemaps use a tileset which is not in the file; they are left empty.");
    m_warnedMissingTileset = true;
    return ImageRef();
  }

  const doc::Tileset& tileset = *it->second;
  const int tw = tileset.tileWidth;
  const int th = tileset.tileHeight;
  if (tilemap.width > kMaxFileImageDimension / tw || tilemap.height > kMaxFileImageDimension / th)
    throw base::Exception("ASE tilemap is too big.");

  const std::vector<uint8_t> rawTiles = inflateExact(tilemap.compressed, size_t(tilemap.width) * tilemap.height * 4);
  const ImageRef image = createEmptyImage(sprite, tilemap.width * tw, tilemap.height * th);

  if (outData)
  {
    outData->width = tilemap.width;
    outData->height = tilemap.height;
    outData->idMask = tilemap.idMask;
    outData->xFlipMask = tilemap.xFlipMask;
    outData->yFlipMask = tilemap.yFlipMask;
    outData->diagonalFlipMask = tilemap.diagonalFlipMask;
    outData->tiles.resize(size_t(tilemap.width) * tilemap.height);
    for (size_t i = 0; i < outData->tiles.size(); ++i)
      outData->tiles[i] = base::serialization::little_endian::read32(&rawTiles[i * 4]);
  }

  if (tileset.tiles.empty())
  {
    if (!m_warnedMissingTiles)
      fop->addWarning(
          "Some tilesets have no tiles in the file (external tilesets are not supported); they are left empty.");
    m_warnedMissingTiles = true;
    return image;
  }

  for (int row = 0; row < tilemap.height; ++row)
  {
    for (int col = 0; col < tilemap.width; ++col)
    {
      const uint32_t t = base::serialization::little_endian::read32(&rawTiles[(size_t(row) * tilemap.width + col) * 4]);
      const uint32_t id = t & tilemap.idMask;
      if (tileset.zeroIsEmpty() ? id == 0 : t == kOldEmptyTile)
        continue;
      if (id >= tileset.tiles.size() || !tileset.tiles[id])
      {
        if (!m_warnedTileId)
          fop->addWarning("Some tilemaps use tiles which are not in their tileset; they are left empty.");
        m_warnedTileId = true;
        continue;
      }

      const bool xFlip = (t & tilemap.xFlipMask) != 0;
      const bool yFlip = (t & tilemap.yFlipMask) != 0;
      const bool diagonalFlip = (t & tilemap.diagonalFlipMask) != 0;
      const Image* src = tileset.tiles[id].get();

      for (int y = 0; y < th; ++y)
      {
        for (int x = 0; x < tw; ++x)
        {
          int u = xFlip ? tw - 1 - x : x;
          int v = yFlip ? th - 1 - y : y;
          if (diagonalFlip)
            std::swap(u, v);
          if (u >= tw || v >= th)
            continue;

          image->putPixel(col * tw + x, row * th + y, get_pixel(src, u, v));
        }
      }
    }
  }

  return image;
}

void AseTilemaps::writeTilesetPayload(FILE* f, const Sprite* sprite, const doc::Tileset& tileset)
{
  const bool hasTiles = !tileset.tiles.empty();
  uint32_t flags = tileset.flags;
  if (hasTiles)
    flags |= kTilesetHasTiles;
  else
    flags &= ~kTilesetHasTiles;

  fputl(tileset.id, f);
  fputl(flags, f);
  fputl(uint32_t(tileset.tiles.size()), f);
  fputw(tileset.tileWidth, f);
  fputw(tileset.tileHeight, f);
  fputw(static_cast<uint16_t>(tileset.baseIndex), f);
  for (int i = 0; i < 14; ++i)
    fputc(0, f);
  fputw(uint16_t(tileset.name.size()), f);
  if (!tileset.name.empty())
    fwrite(tileset.name.data(), 1, tileset.name.size(), f);

  if (flags & kTilesetHasExternal)
  {
    fputl(tileset.externalFileId, f);
    fputl(tileset.externalTilesetId, f);
  }

  if (hasTiles)
  {
    const PixelFormat fmt = sprite->pixelFormat();
    const int bpp = bytesPerPixel(fmt);
    const size_t tileBytes = size_t(tileset.tileWidth) * tileset.tileHeight * bpp;
    std::vector<uint8_t> raw(tileBytes * tileset.tiles.size(), 0);
    for (size_t ti = 0; ti < tileset.tiles.size(); ++ti)
    {
      const Image* img = tileset.tiles[ti].get();
      if (!img)
        continue;
      uint8_t* dst = raw.data() + ti * tileBytes;
      for (int y = 0; y < tileset.tileHeight; ++y)
        for (int x = 0; x < tileset.tileWidth; ++x)
          writeColor(fmt, get_pixel(img, x, y), dst + (size_t(y) * tileset.tileWidth + x) * bpp);
    }
    const std::vector<uint8_t> compressed = deflateBuffer(raw);
    fputl(uint32_t(compressed.size()), f);
    if (!compressed.empty())
      fwrite(compressed.data(), 1, compressed.size(), f);
  }
}

void AseTilemaps::writeTilemapCelPayload(FILE* f, const doc::TilemapData& data)
{
  fputw(data.width, f);
  fputw(data.height, f);
  fputw(32, f); // bits per tile
  fputl(data.idMask, f);
  fputl(data.xFlipMask, f);
  fputl(data.yFlipMask, f);
  fputl(data.diagonalFlipMask, f);
  for (int i = 0; i < 10; ++i)
    fputc(0, f);

  const size_t count = size_t(data.width) * size_t(data.height);
  std::vector<uint8_t> raw(count * 4, 0);
  for (size_t i = 0; i < count; ++i)
  {
    const uint32_t t = i < data.tiles.size() ? data.tiles[i] : notile;
    raw[i * 4 + 0] = uint8_t(t & 0xff);
    raw[i * 4 + 1] = uint8_t((t >> 8) & 0xff);
    raw[i * 4 + 2] = uint8_t((t >> 16) & 0xff);
    raw[i * 4 + 3] = uint8_t((t >> 24) & 0xff);
  }
  const std::vector<uint8_t> compressed = deflateBuffer(raw);
  if (!compressed.empty())
    fwrite(compressed.data(), 1, compressed.size(), f);
}

} // namespace app
