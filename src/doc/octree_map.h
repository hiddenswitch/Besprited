// Besprited | Copyright (C) 2026 Veritaware
//
// This file is released under the terms of the MIT license.

#pragma once

#include "doc/color.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

namespace doc
{
class Image;
class Palette;

// Fast 8-level RGB Octree color quantizer and nearest-palette-color lookup table.
class OctreeMap
{
public:
  OctreeMap();
  ~OctreeMap();

  void clear();

  // Feed pixels from an RGBA/Grayscale image into the octree histogram.
  void feedImage(const Image* image, bool ignoreTransparent = true);

  // Feed a single RGBA color with optional weight.
  void addColor(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255, uint64_t weight = 1);

  // Reduce the octree to at most maxColors entries, populate `palette`, and
  // build internal mapping state for subsequent mapColor() calls.
  // If maskIndex >= 0 and transparent pixels were observed, reserves maskIndex for rgba(0,0,0,0).
  void makePalette(Palette* palette, int maxColors, int maskIndex = -1);

  // Populate lookup table directly from an existing palette.
  void regenerateMap(const Palette* palette, int maskIndex = -1);

  // Fast nearest-color index lookup for (r, g, b, a).
  int mapColor(int r, int g, int b, int a = 255) const;

private:
  struct Node
  {
    bool isLeaf = false;
    uint64_t pixelCount = 0;
    uint64_t rSum = 0;
    uint64_t gSum = 0;
    uint64_t bSum = 0;
    int paletteIndex = -1;
    std::array<std::unique_ptr<Node>, 8> children{};
  };

  static int childIndex(uint8_t r, uint8_t g, uint8_t b, int level);
  void collectLeaves(const Node* node, std::vector<const Node*>& out) const;
  void collectReducible(Node* node, int level, std::array<std::vector<Node*>, 8>& byLevel);

  std::unique_ptr<Node> m_root;
  size_t m_leafCount = 0;
  bool m_sawTransparent = false;
  int m_maskIndex = -1;
  std::vector<color_t> m_paletteEntries;
};

} // namespace doc
