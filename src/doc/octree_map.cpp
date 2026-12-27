// Besprited | Copyright (C) 2026 Veritaware
//
// This file is released under the terms of the MIT license.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "doc/octree_map.h"

#include "doc/image.h"
#include "doc/palette.h"
#include "doc/primitives.h"

#include <algorithm>
#include <limits>

namespace doc
{

OctreeMap::OctreeMap()
  : m_root(std::make_unique<Node>())
{
}

OctreeMap::~OctreeMap() = default;

void OctreeMap::clear()
{
  m_root = std::make_unique<Node>();
  m_leafCount = 0;
  m_sawTransparent = false;
  m_maskIndex = -1;
  m_paletteEntries.clear();
}

int OctreeMap::childIndex(uint8_t r, uint8_t g, uint8_t b, int level)
{
  const int shift = 7 - level;
  return (((r >> shift) & 1) << 2) | (((g >> shift) & 1) << 1) | ((b >> shift) & 1);
}

void OctreeMap::addColor(uint8_t r, uint8_t g, uint8_t b, uint8_t a, uint64_t weight)
{
  if (a == 0)
  {
    m_sawTransparent = true;
    return;
  }
  Node* cur = m_root.get();
  for (int level = 0; level < 8; ++level)
  {
    const int idx = childIndex(r, g, b, level);
    if (!cur->children[idx])
    {
      cur->children[idx] = std::make_unique<Node>();
      if (level == 7)
      {
        cur->children[idx]->isLeaf = true;
        ++m_leafCount;
      }
    }
    cur = cur->children[idx].get();
    if (cur->isLeaf)
      break;
  }
  cur->pixelCount += weight;
  cur->rSum += uint64_t(r) * weight;
  cur->gSum += uint64_t(g) * weight;
  cur->bSum += uint64_t(b) * weight;
}

void OctreeMap::feedImage(const Image* image, bool ignoreTransparent)
{
  if (!image)
    return;
  for (int y = 0; y < image->height(); ++y)
  {
    for (int x = 0; x < image->width(); ++x)
    {
      const color_t c = get_pixel(image, x, y);
      if (image->pixelFormat() == IMAGE_RGB)
      {
        const uint8_t a = rgba_geta(c);
        if (ignoreTransparent && a == 0)
        {
          m_sawTransparent = true;
          continue;
        }
        addColor(rgba_getr(c), rgba_getg(c), rgba_getb(c), a, 1);
      }
      else if (image->pixelFormat() == IMAGE_GRAYSCALE)
      {
        const uint8_t v = graya_getv(c);
        const uint8_t a = graya_geta(c);
        if (ignoreTransparent && a == 0)
        {
          m_sawTransparent = true;
          continue;
        }
        addColor(v, v, v, a, 1);
      }
    }
  }
}

void OctreeMap::collectReducible(Node* node, int level, std::array<std::vector<Node*>, 8>& byLevel)
{
  if (!node || node->isLeaf)
    return;
  bool hasChildren = false;
  for (auto& ch : node->children)
  {
    if (ch)
    {
      hasChildren = true;
      collectReducible(ch.get(), level + 1, byLevel);
    }
  }
  if (hasChildren && level < 8)
    byLevel[level].push_back(node);
}

void OctreeMap::collectLeaves(const Node* node, std::vector<const Node*>& out) const
{
  if (!node)
    return;
  if (node->isLeaf)
  {
    if (node->pixelCount > 0)
      out.push_back(node);
    return;
  }
  for (const auto& ch : node->children)
    if (ch)
      collectLeaves(ch.get(), out);
}

void OctreeMap::makePalette(Palette* palette, int maxColors, int maskIndex)
{
  if (!palette)
    return;
  maxColors = std::clamp(maxColors, 1, 256);
  const bool reserveMask = (maskIndex >= 0 && maskIndex < maxColors && m_sawTransparent);
  const size_t targetLeaves = static_cast<size_t>(std::max(1, maxColors - (reserveMask ? 1 : 0)));

  // Iteratively collapse deepest lowest-weight interior nodes until leafCount <= targetLeaves.
  while (m_leafCount > targetLeaves)
  {
    std::array<std::vector<Node*>, 8> byLevel;
    collectReducible(m_root.get(), 0, byLevel);

    Node* best = nullptr;
    for (int lvl = 7; lvl >= 0 && !best; --lvl)
    {
      uint64_t bestWeight = std::numeric_limits<uint64_t>::max();
      for (Node* n : byLevel[lvl])
      {
        // Prefer nodes whose children are all leaves so reduction is strictly bottom-up.
        bool allChildrenLeaves = true;
        uint64_t sum = 0;
        for (const auto& ch : n->children)
        {
          if (ch)
          {
            if (!ch->isLeaf)
            {
              allChildrenLeaves = false;
              break;
            }
            sum += ch->pixelCount;
          }
        }
        if (allChildrenLeaves && sum < bestWeight)
        {
          bestWeight = sum;
          best = n;
        }
      }
    }
    if (!best)
      break;

    size_t mergedChildren = 0;
    for (auto& ch : best->children)
    {
      if (ch)
      {
        best->pixelCount += ch->pixelCount;
        best->rSum += ch->rSum;
        best->gSum += ch->gSum;
        best->bSum += ch->bSum;
        ch.reset();
        ++mergedChildren;
      }
    }
    best->isLeaf = true;
    if (mergedChildren > 1)
      m_leafCount -= (mergedChildren - 1);
  }

  std::vector<const Node*> leaves;
  collectLeaves(m_root.get(), leaves);
  std::sort(leaves.begin(), leaves.end(),
            [](const Node* a, const Node* b) { return a->pixelCount > b->pixelCount; });
  if (leaves.size() > targetLeaves)
    leaves.resize(targetLeaves);

  const int finalSize = std::max(1, static_cast<int>(leaves.size()) + (reserveMask ? 1 : 0));
  palette->resize(finalSize);
  int slot = 0;
  for (const Node* leaf : leaves)
  {
    if (reserveMask && slot == maskIndex)
    {
      palette->setEntry(slot, rgba(0, 0, 0, 0));
      ++slot;
    }
    const uint8_t r = static_cast<uint8_t>(std::min<uint64_t>(255, (leaf->rSum + leaf->pixelCount / 2) / leaf->pixelCount));
    const uint8_t g = static_cast<uint8_t>(std::min<uint64_t>(255, (leaf->gSum + leaf->pixelCount / 2) / leaf->pixelCount));
    const uint8_t b = static_cast<uint8_t>(std::min<uint64_t>(255, (leaf->bSum + leaf->pixelCount / 2) / leaf->pixelCount));
    palette->setEntry(slot, rgba(r, g, b, 255));
    ++slot;
  }
  if (reserveMask && slot <= maskIndex && maskIndex < finalSize)
    palette->setEntry(maskIndex, rgba(0, 0, 0, 0));

  regenerateMap(palette, reserveMask ? maskIndex : -1);
}

void OctreeMap::regenerateMap(const Palette* palette, int maskIndex)
{
  m_maskIndex = maskIndex;
  m_paletteEntries.clear();
  if (!palette)
    return;
  m_paletteEntries.reserve(palette->size());
  for (int i = 0; i < palette->size(); ++i)
    m_paletteEntries.push_back(palette->entry(i));
}

int OctreeMap::mapColor(int r, int g, int b, int a) const
{
  if (m_paletteEntries.empty())
    return 0;
  if (a == 0 && m_maskIndex >= 0 && m_maskIndex < static_cast<int>(m_paletteEntries.size()))
    return m_maskIndex;

  int bestIdx = 0;
  int64_t bestDist = std::numeric_limits<int64_t>::max();
  for (int i = 0; i < static_cast<int>(m_paletteEntries.size()); ++i)
  {
    if (i == m_maskIndex && a > 0)
      continue;
    const color_t c = m_paletteEntries[i];
    const int64_t dr = int64_t(r) - int64_t(rgba_getr(c));
    const int64_t dg = int64_t(g) - int64_t(rgba_getg(c));
    const int64_t db = int64_t(b) - int64_t(rgba_getb(c));
    const int64_t da = int64_t(a) - int64_t(rgba_geta(c));
    // Perceptually weighted RGB distance + alpha distance
    const int64_t dist = dr * dr * 2 + dg * dg * 4 + db * db * 3 + da * da * 4;
    if (dist < bestDist)
    {
      bestDist = dist;
      bestIdx = i;
      if (dist == 0)
        break;
    }
  }
  return bestIdx;
}

} // namespace doc
