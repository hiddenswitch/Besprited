// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace doc
{
class Sprite;
}

namespace app
{
struct LuauLimits
{
  size_t maxMemoryBytes = 32u * 1024u * 1024u; // 32 MiB hard heap cap via custom lua_Alloc
  uint64_t maxInterruptTicks = 2000000u;       // Hard VM loop/call interrupt cap
  int64_t maxWallMs = 2000;                    // 2.0s hard wall-clock budget
  size_t maxSourceBytes = 65536u;              // 64 KiB max script source
  size_t maxStdoutBytes = 16384u;              // 16 KiB max print output
  size_t maxPlanBytes = 1900000u;              // 1.9 MiB max generated transaction plan
  int maxExports = 4;                          // Max inline Image:saveAs exports
  int64_t maxImagePixels = 4194304;            // 4 Mi px max canvas/image budget
};

struct LuauRequest
{
  std::string source;
  std::map<std::string, std::string> params;
  std::string filename;
  int activeFrame = 0;
  int activeLayer = 0;
  LuauLimits limits{};
};

struct LuauExportImage
{
  int width = 0;
  int height = 0;
  std::vector<uint8_t> rgba;
};

struct LuauStats
{
  size_t memoryPeakBytes = 0;
  uint64_t interruptTicks = 0;
  int64_t elapsedMs = 0;
};

struct LuauResult
{
  std::string stdoutText;
  bool saveRequested = false;
  std::string plan;
  std::vector<LuauExportImage> exports;
  LuauStats stats{};
};

// Executes an untrusted drawing script inside a strictly budgeted, sandboxed
// embedded Roblox Luau VM directly against the live doc::Sprite (read-only),
// returning a deterministic declarative transaction plan for DocumentEngine::structure.
LuauResult runLuauDrawingScript(const doc::Sprite* sprite, const LuauRequest& request);
} // namespace app
