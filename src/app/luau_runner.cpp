// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#include "app/luau_runner.h"

#include "doc/blend_mode.h"
#include "doc/cel.h"
#include "doc/frame_tag.h"
#include "doc/image.h"
#include "doc/layer.h"
#include "doc/layer_tilemap.h"
#include "doc/palette.h"
#include "doc/sprite.h"
#include "doc/tileset.h"

#include "lua.h"
#include "luacode.h"
#include "lualib.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace app
{
namespace
{
struct BudgetState
{
  LuauLimits limits;
  size_t liveBytes = 0;
  size_t peakBytes = 0;
  uint64_t ticks = 0;
  std::chrono::steady_clock::time_point startTime;
  std::chrono::steady_clock::time_point deadline;
  bool enforceTime = false;
  bool memoryExceeded = false;
  bool timeExceeded = false;
  bool tickExceeded = false;
};

void* budgetedAlloc(void* ud, void* ptr, size_t osize, size_t nsize)
{
  auto* b = static_cast<BudgetState*>(ud);
  if (nsize == 0)
  {
    if (ptr)
    {
      b->liveBytes = (osize <= b->liveBytes) ? (b->liveBytes - osize) : 0;
      std::free(ptr);
    }
    return nullptr;
  }

  const size_t prev = ptr ? osize : 0;
  if (nsize > prev)
  {
    const size_t delta = nsize - prev;
    if (delta > b->limits.maxMemoryBytes || b->liveBytes > b->limits.maxMemoryBytes - delta)
    {
      b->memoryExceeded = true;
      return nullptr;
    }
  }

  void* next = std::realloc(ptr, nsize);
  if (!next)
  {
    b->memoryExceeded = true;
    return nullptr;
  }
  b->liveBytes = b->liveBytes - prev + nsize;
  if (b->liveBytes > b->peakBytes)
    b->peakBytes = b->liveBytes;
  return next;
}

void budgetedInterrupt(lua_State* L, int gc)
{
  // Never throw a Lua error while inside a GC step.
  if (gc >= 0)
    return;
  auto* b = static_cast<BudgetState*>(lua_getthreaddata(L));
  if (!b || !b->enforceTime)
    return;

  ++b->ticks;
  if (b->ticks > b->limits.maxInterruptTicks)
  {
    b->tickExceeded = true;
    luaL_error(L, "Luau instruction budget exceeded");
  }
  if ((b->ticks & 255u) == 0u)
  {
    if (std::chrono::steady_clock::now() > b->deadline)
    {
      b->timeExceeded = true;
      luaL_error(L, "Luau time limit exceeded");
    }
  }
}

// Host-only C helper (never placed into user env) that compiles and runs the
// untrusted Luau script inside the curated sandboxed environment table.
int l_execUserLuau(lua_State* L)
{
  size_t srcLen = 0;
  const char* src = luaL_checklstring(L, 1, &srcLen);
  luaL_checktype(L, 2, LUA_TTABLE);

  lua_CompileOptions opts{};
  opts.optimizationLevel = 1;
  opts.debugLevel = 1;
  opts.coverageLevel = 0;

  size_t bcLen = 0;
  char* bc = luau_compile(src, srcLen, &opts, &bcLen);
  if (!bc)
    luaL_error(L, "Luau compilation failed (out of memory)");

  const int loadRc = luau_load(L, "@workshop", bc, bcLen, 0);
  std::free(bc);
  if (loadRc != 0)
    lua_error(L);

  // Bind the curated sandboxed environment as the user chunk's globals.
  lua_pushvalue(L, 2);
  lua_setfenv(L, -2);

  auto* b = static_cast<BudgetState*>(lua_getthreaddata(L));
  if (b)
  {
    b->startTime = std::chrono::steady_clock::now();
    b->deadline = b->startTime + std::chrono::milliseconds(b->limits.maxWallMs);
    b->enforceTime = true;
  }

  const int callRc = lua_pcall(L, 0, 0, 0);
  if (callRc != 0)
    lua_error(L);
  return 0;
}

// Embedded Luau drawing runtime (replaces Python lua_runner.py + drawing.lua).
// Uses native Luau `bit32`, `buffer`, `//`, and strict integer/range validation.
constexpr const char kLuauDrawingRuntime[] = R"LUAU(
local input, source = ...

local function int(n, lo, hi)
  assert(type(n) == "number" and n == n and n % 1 == 0 and n >= -9007199254740991 and n <= 9007199254740991, "expected integer")
  assert(n >= lo and n <= hi, "value out of range")
  return n
end

local function byte(v)
  return int(v, 0, 255)
end

local function hex(s)
  return (string.gsub(s, ".", function(c)
    return string.format("%02x", string.byte(c))
  end))
end

local function label(s)
  assert(type(s) == "string" and utf8.len(s) ~= nil and #s > 0 and #s <= 255 and not string.find(s, "%c"), "invalid layer/tag name")
  return hex(s)
end

local function frameNum(f)
  return type(f) == "table" and f.frameNumber or f
end

local function Point(x, y)
  if type(x) == "table" then
    return Point(x.x or x[1], x.y or x[2])
  end
  return { x = x or 0, y = y or 0 }
end

local function Rectangle(x, y, w, h)
  if type(x) == "table" then
    return Rectangle(x.x, x.y, x.width, x.height)
  end
  return { x = x or 0, y = y or 0, width = w or 0, height = h or 0 }
end

local pc = {}
function pc.rgba(r, g, b, a)
  return bit32.bor(
    byte(r),
    bit32.lshift(byte(g), 8),
    bit32.lshift(byte(b), 16),
    bit32.lshift(byte(a == nil and 255 or a), 24)
  )
end
function pc.rgbaR(v) return bit32.band(v, 255) end
function pc.rgbaG(v) return bit32.band(bit32.rshift(v, 8), 255) end
function pc.rgbaB(v) return bit32.band(bit32.rshift(v, 16), 255) end
function pc.rgbaA(v) return bit32.band(bit32.rshift(v, 24), 255) end

local function Color(r, g, b, a)
  local idx
  if type(r) == "table" then
    idx = r.index
    r, g, b, a = r.r or r.red or 0, r.g or r.green or 0, r.b or r.blue or 0, r.a or r.alpha or 255
  end
  local v = pc.rgba(r or 0, g or 0, b or 0, a)
  return {
    red = pc.rgbaR(v),
    green = pc.rgbaG(v),
    blue = pc.rgbaB(v),
    alpha = pc.rgbaA(v),
    rgbaPixel = v,
    index = idx,
  }
end

local function unpackColor(v)
  return Color(pc.rgbaR(v), pc.rgbaG(v), pc.rgbaB(v), pc.rgbaA(v))
end

local function pixelVal(c, indexed)
  if type(c) == "table" then
    if indexed then
      return byte(assert(c.index, "use a palette index"))
    end
    return pc.rgba(c.red, c.green, c.blue, c.alpha)
  end
  return int(c, 0, indexed and 255 or 0xffffffff)
end

local function Palette(n)
  local p = {}
  for i = 1, int(n or 256, 1, 256) do
    p[i] = 0xff000000
  end
  function p:setColor(i, c)
    self[int(i, 0, #self - 1) + 1] = pixelVal(c, false)
  end
  function p:getColor(i)
    local c = unpackColor(self[int(i, 0, #self - 1) + 1])
    c.index = i
    return c
  end
  return p
end

local RGB, INDEXED = 0, 2
local exports, logs = {}, {}
local maxStdout = input.maxStdoutBytes or 16384
local maxExports = input.maxExports or 4
local maxImagePixels = input.maxImagePixels or 4194304
local logBytes = 0

local function output(...)
  local count = select("#", ...)
  local parts = table.create(count)
  for i = 1, count do
    parts[i] = tostring(select(i, ...))
  end
  local line = table.concat(parts, "\t")
  if logBytes < maxStdout then
    logs[#logs + 1] = line
    logBytes += #line + 1
  end
end

local methods = {}
local function Image(w, h, mode)
  local spec = type(w) == "table" and w or { width = w, height = h, colorMode = mode or RGB }
  local width = int(spec.width, 1, 65535)
  local height = int(spec.height, 1, 65535)
  assert(width * height <= maxImagePixels, "image too large")
  local cm = spec.colorMode or RGB
  local mask = spec.transparentColor or 0
  local im = setmetatable({
    width = width,
    height = height,
    colorMode = cm,
    mask = mask,
    spec = spec,
    pixelsData = {},
  }, { __index = methods })
  if spec.pixelsData then
    im.spec = spec.spec
    im.mask = spec.mask
    for k, v in pairs(spec.pixelsData) do
      im.pixelsData[k] = v
    end
  end
  return im
end

function methods:getPixel(x, y)
  if x < 0 or y < 0 or x >= self.width or y >= self.height then
    return self.mask
  end
  return self.pixelsData[y * self.width + x + 1] or self.mask
end

function methods:drawPixel(x, y, c)
  if x >= 0 and y >= 0 and x < self.width and y < self.height then
    local xi = int(x, 0, self.width - 1)
    local yi = int(y, 0, self.height - 1)
    self.pixelsData[yi * self.width + xi + 1] = pixelVal(c, self.colorMode == INDEXED)
  end
end

function methods:clear(c)
  self.pixelsData = {}
  local v = pixelVal(c == nil and self.mask or c, self.colorMode == INDEXED)
  if v ~= self.mask then
    for i = 1, self.width * self.height do
      self.pixelsData[i] = v
    end
  end
end

function methods:clone()
  return Image(self)
end

function methods:pixels(rect)
  rect = rect or Rectangle(0, 0, self.width, self.height)
  local x0, y0 = math.max(0, rect.x), math.max(0, rect.y)
  local x1, y1 = math.min(self.width, rect.x + rect.width), math.min(self.height, rect.y + rect.height)
  local x, y = x0 - 1, y0
  local mt = {
    __call = function(p, c)
      if c ~= nil then
        self:drawPixel(p.x, p.y, c)
      else
        return self:getPixel(p.x, p.y)
      end
    end,
  }
  return function()
    x += 1
    if x >= x1 then
      x, y = x0, y + 1
    end
    if x < x1 and y < y1 then
      return setmetatable({ x = x, y = y }, mt)
    end
    return nil
  end
end

function methods:shrinkBounds(bg)
  local l, t, r, b = self.width, self.height, -1, -1
  local target = bg == nil and self.mask or bg
  for p in self:pixels() do
    if p() ~= target then
      l = math.min(l, p.x)
      t = math.min(t, p.y)
      r = math.max(r, p.x)
      b = math.max(b, p.y)
    end
  end
  if r < 0 then
    return Rectangle()
  end
  return Rectangle(l, t, r - l + 1, b - t + 1)
end

local function blend(dst, src, alpha)
  local a = math.floor(pc.rgbaA(src) * alpha / 255 + 0.5)
  if a == 0 then
    return dst
  end
  local b = pc.rgbaA(dst) * (255 - a) / 255
  local function channel(get)
    return math.floor((get(src) * a + get(dst) * b) / (a + b) + 0.5)
  end
  return pc.rgba(channel(pc.rgbaR), channel(pc.rgbaG), channel(pc.rgbaB), math.floor(a + b + 0.5))
end

function methods:drawImage(im, pos, opacity, pal)
  pos = pos or Point()
  for p in im:pixels() do
    local x, y, v = p.x + pos.x, p.y + pos.y, p()
    if im.colorMode == INDEXED and v ~= im.mask then
      if self.colorMode == INDEXED then
        self:drawPixel(x, y, v)
      else
        self:drawPixel(x, y, blend(self:getPixel(x, y), assert(pal[v + 1]), opacity or 255))
      end
    elseif im.colorMode == RGB then
      assert(self.colorMode == RGB, "cannot quantize RGB to indexed")
      self:drawPixel(x, y, blend(self:getPixel(x, y), v, opacity or 255))
    end
  end
end

function methods:drawSprite(sprite, f, pos)
  pos = pos or Point()
  local function draw(layers, alpha)
    for _, l in ipairs(layers) do
      if l.isVisible then
        local opacity = alpha * l.opacity / 255
        if l.isGroup then
          draw(l.layers, opacity)
        else
          local c = l:cel(f or 1)
          if c then
            assert(l.blendMode == "normal" or l.blendMode == "Normal", "drawSprite needs normal blending")
            self:drawImage(c.image, Point(pos.x + c.position.x, pos.y + c.position.y), opacity * c.opacity / 255, sprite.palettes[1])
          end
        end
      end
    end
  end
  draw(sprite.layers, 255)
end

local active
function methods:saveAs(options)
  assert(#exports < maxExports and self.width * self.height <= 65536, "inline image limit")
  local pal = type(options) == "table" and options.palette or active.palettes[1]
  local total = self.width * self.height
  local outBuf = buffer.create(total * 4)
  local off = 0
  for y = 0, self.height - 1 do
    for x = 0, self.width - 1 do
      local v = self:getPixel(x, y)
      if self.colorMode == INDEXED then
        v = v == self.mask and 0 or assert(pal[v + 1])
      end
      buffer.writeu32(outBuf, off, v)
      off += 4
    end
  end
  exports[#exports + 1] = { width = self.width, height = self.height, bytes = buffer.tostring(outBuf) }
  return true
end

local spriteMethods = {}
local function makeBaseSprite(w, h, mode, mask)
  local spec = { width = w, height = h, colorMode = mode, transparentColor = mask }
  return setmetatable({
    width = w,
    height = h,
    colorMode = mode,
    transparentColor = mask,
    spec = spec,
    frames = {},
    layers = {},
    all = {},
    cels = {},
    tags = {},
    slices = {},
    palettes = {},
    filename = input.name or "",
  }, { __index = spriteMethods })
end

local function addLayer(s, group, parent)
  local l = {
    name = group and "Group" or "Layer",
    isGroup = group,
    isImage = not group,
    isVisible = true,
    isEditable = true,
    opacity = 255,
    blendMode = "normal",
    parent = parent or s,
    layers = {},
    cels = {},
    sprite = s,
    index = #s.all,
  }
  function l:cel(f)
    local fn = frameNum(f)
    for _, c in ipairs(self.cels) do
      if c.frameNumber == fn then
        return c
      end
    end
    return nil
  end
  s.all[#s.all + 1] = l
  table.insert(l.parent.layers, l)
  return l
end

function spriteMethods:newLayer(parent)
  return addLayer(self, false, parent)
end
function spriteMethods:newGroup(parent)
  return addLayer(self, true, parent)
end
function spriteMethods:newEmptyFrame()
  local f = { frameNumber = #self.frames + 1, duration = 0.1 }
  table.insert(self.frames, f)
  return f
end
function spriteMethods:newFrame(from)
  local sourceFrame = frameNum(from or #self.frames)
  local f = self:newEmptyFrame()
  f.duration = self.frames[sourceFrame].duration
  for _, l in ipairs(self.all) do
    local c = l:cel(sourceFrame)
    if c then
      self:newCel(l, f, c.image:clone(), Point(c.position)).opacity = c.opacity
    end
  end
  return f
end
function spriteMethods:newCel(layer, f, im, pos)
  local n = int(frameNum(f or 1), 1, #self.frames)
  assert(layer.sprite == self and not layer.isGroup, "expected image layer")
  local c = layer:cel(n)
  if not c then
    c = { frame = self.frames[n], frameNumber = n, layer = layer, opacity = 255 }
    table.insert(layer.cels, c)
    table.insert(self.cels, c)
  end
  c.image = im or Image(self.spec)
  c.position = pos or Point()
  return c
end
function spriteMethods:newTag(a, b)
  local tag = {
    fromFrame = assert(self.frames[frameNum(a)]),
    toFrame = assert(self.frames[frameNum(b)]),
    name = "Tag",
    aniDir = 0,
    repeats = 0,
    color = Color(0, 0, 0, 255),
  }
  table.insert(self.tags, tag)
  return tag
end
function spriteMethods:newSlice(bounds)
  local b = bounds and Rectangle(bounds) or Rectangle(0, 0, self.width, self.height)
  local sl = {
    name = "Slice",
    bounds = b,
    center = nil,
    pivot = nil,
  }
  table.insert(self.slices, sl)
  return sl
end
function spriteMethods:setPalette(p)
  self.palettes[1] = p
end

local function Sprite(w, h, mode)
  local s = makeBaseSprite(w, h, mode or RGB, 0)
  s:newEmptyFrame()
  s:newCel(s:newLayer(), 1, Image(s.spec))
  s:setPalette(Palette(256))
  return s
end

local save = false
function spriteMethods:saveAs(path)
  if self == active and (not path or path == self.filename) then
    save = true
    return true
  end
  local im = Image(self.spec)
  im:drawSprite(self, 1)
  return im:saveAs({ palette = self.palettes[1] })
end

-- Hydrate active sprite directly from C++-provided tables & binary pixel buffers
active = makeBaseSprite(input.width, input.height, input.indexed and INDEXED or RGB, math.max(0, input.transparentIndex))
for _, duration in ipairs(input.durations) do
  active:newEmptyFrame().duration = duration / 1000
end
for _, a in ipairs(input.palettes) do
  local pal = Palette(#a - 1)
  for i = 2, #a do
    pal[i - 1] = a[i]
  end
  table.insert(active.palettes, pal)
end

local originals = {}
for _, l in ipairs(input.layers) do
  originals[l.index + 1] = l
end
for _, l in ipairs(originals) do
  local layer = addLayer(active, l.kind == "group")
  layer.name = l.name
  layer.isVisible = l.visible
  layer.isEditable = l.editable
  layer.opacity = l.opacity
  layer.blendMode = l.blendMode
  layer.isTilemap = l.isTilemap == true
  if l.isTilemap then
    layer.tilesetIndex = l.tilesetIndex
  end
end
active.layers = {}
for i, l in ipairs(originals) do
  local layer = active.all[i]
  layer.parent = active.all[l.parentIndex + 1] or active
  table.insert(layer.parent.layers, layer)
end

local function celPixelsChanged(im, origBuf, indexed)
  local total = im.width * im.height
  if indexed then
    if buffer.len(origBuf) ~= total then
      return true
    end
    for i = 1, total do
      local v = pixelVal(im.pixelsData[i] == nil and im.mask or im.pixelsData[i], true)
      if v ~= buffer.readu8(origBuf, i - 1) then
        return true
      end
    end
    return false
  else
    if buffer.len(origBuf) ~= total * 4 then
      return true
    end
    for i = 1, total do
      local v = pixelVal(im.pixelsData[i] == nil and im.mask or im.pixelsData[i], false)
      if v ~= buffer.readu32(origBuf, (i - 1) * 4) then
        return true
      end
    end
    return false
  end
end

local old = {}
for _, a in ipairs(input.cels) do
  local im = Image(a.width, a.height, active.colorMode)
  im.mask = active.transparentColor
  local buf = a.pixels
  local total = a.width * a.height
  if input.indexed then
    for i = 1, total do
      local v = buffer.readu8(buf, i - 1)
      if v ~= im.mask then
        im.pixelsData[i] = v
      end
    end
  else
    for i = 1, total do
      local v = buffer.readu32(buf, (i - 1) * 4)
      if v ~= im.mask then
        im.pixelsData[i] = v
      end
    end
  end
  local c = active:newCel(active.all[a.layer + 1], a.frame + 1, im, Point(a.x, a.y))
  c.opacity = a.opacity
  if a.tilemap then
    local tw, th, tbuf = a.tilemap.width, a.tilemap.height, a.tilemap.tiles
    local origTiles = table.create(tw * th)
    local curTiles = table.create(tw * th)
    for i = 1, tw * th do
      local tv = buffer.readu32(tbuf, (i - 1) * 4)
      origTiles[i] = tv
      curTiles[i] = tv
    end
    c.tileWidth = tw
    c.tileHeight = th
    c._origTiles = origTiles
    c._curTiles = curTiles
    function c:getTile(tx, ty)
      local ix = int(tx, 0, self.tileWidth - 1)
      local iy = int(ty, 0, self.tileHeight - 1)
      return self._curTiles[iy * self.tileWidth + ix + 1]
    end
    function c:setTile(tx, ty, tileVal)
      local ix = int(tx, 0, self.tileWidth - 1)
      local iy = int(ty, 0, self.tileHeight - 1)
      self._curTiles[iy * self.tileWidth + ix + 1] = int(tileVal, 0, 0xffffffff)
    end
  end
  old[c] = a
end

for _, a in ipairs(input.tags) do
  local tag = active:newTag(a.from + 1, a.to + 1)
  tag.repeats = a.repeats
  tag.aniDir = a.aniDir
  tag.color = unpackColor(a.color)
  tag.name = a.name
end

for _, a in ipairs(input.slices or {}) do
  local sl = active:newSlice(Rectangle(a.x, a.y, a.width, a.height))
  sl.name = a.name
  if bit32.band(a.flags, 1) ~= 0 then
    sl.center = Rectangle(a.cx, a.cy, a.cw, a.ch)
  end
  if bit32.band(a.flags, 2) ~= 0 then
    sl.pivot = Point(a.px, a.py)
  end
end

local appObj = {
  activeSprite = active,
  sprite = active,
  params = input.params,
  pixelColor = pc,
  activeFrame = active.frames[input.frame + 1],
  activeLayer = active.all[(input.layer or 0) + 1],
}
appObj.activeCel = appObj.activeLayer and appObj.activeLayer:cel(appObj.activeFrame)
if appObj.activeLayer and not appObj.activeLayer.isGroup and not appObj.activeCel then
  appObj.activeCel = active:newCel(appObj.activeLayer, appObj.activeFrame, Image(active.spec))
  old[appObj.activeCel] = { virtual = true }
end
appObj.activeImage = appObj.activeCel and appObj.activeCel.image
function appObj.transaction(name, fn)
  return (fn or name)()
end
function appObj.refresh() end

local env = {
  app = appObj,
  Point = Point,
  Rectangle = Rectangle,
  Color = Color,
  Palette = Palette,
  Image = Image,
  Sprite = Sprite,
  ColorMode = { RGB = RGB, INDEXED = INDEXED },
  AniDir = { FORWARD = 0, REVERSE = 1, PING_PONG = 2 },
  print = output,
  assert = assert,
  error = error,
  ipairs = ipairs,
  pairs = pairs,
  next = next,
  select = select,
  tonumber = tonumber,
  tostring = tostring,
  type = type,
  typeof = typeof,
  pcall = pcall,
  xpcall = xpcall,
  unpack = unpack,
  _VERSION = "Luau",
}

for key, lib in pairs({
  math = math,
  string = string,
  table = table,
  utf8 = utf8,
  bit32 = bit32,
  buffer = buffer,
  vector = vector,
}) do
  if lib then
    local copy = {}
    for k, v in pairs(lib) do
      if k ~= "dump" then
        copy[k] = v
      end
    end
    table.freeze(copy)
    env[key] = copy
  end
end

__besprited_exec(source, env)

-- Diff mutated sprite state into the bounded declarative transaction plan
local plan = {}
local function emit(...)
  plan[#plan + 1] = table.concat({ ... }, " ")
end

assert(active.width == input.width and active.height == input.height, "cannot resize the active sprite")
for i, f in ipairs(active.frames) do
  if i > #input.durations then
    emit("F")
  end
  local ms = int(math.floor(f.duration * 1000 + 0.5), 1, 65535)
  if ms ~= input.durations[i] then
    emit("D", i - 1, ms)
  end
end

for i, pal in ipairs(active.palettes) do
  local a = input.palettes[i]
  local changed = #pal ~= #a - 1
  local colors = table.create(#pal)
  for j, v in ipairs(pal) do
    colors[j] = pixelVal(v, false)
    changed = changed or v ~= a[j + 1]
  end
  if changed then
    emit("P", a[1], #pal, table.concat(colors, " "))
  end
end

if input.indexed and active.transparentColor ~= input.transparentIndex then
  emit("M", byte(active.transparentColor))
end

for i, l in ipairs(active.all) do
  if not originals[i] then
    emit(l.isGroup and "G" or "L", -1, label(l.name))
  end
end

for i, l in ipairs(active.all) do
  local origin = originals[i]
  local parent = l.parent == active and -1 or int(l.parent.index, 0, #active.all - 1)
  if not origin or l.name ~= origin.name or parent ~= origin.parentIndex or l.isVisible ~= origin.visible or l.opacity ~= origin.opacity then
    emit("R", i - 1, parent, l.isVisible and 1 or 0, byte(l.opacity), label(l.name))
  end
end

for i, t in ipairs(active.tags) do
  local a = input.tags[i]
  local start = int(frameNum(t.fromFrame), 1, #active.frames) - 1
  local stop = int(frameNum(t.toFrame), 1, #active.frames) - 1
  local repeats = int(t.repeats, 0, 65535)
  local dir = int(t.aniDir, 0, 2)
  local tint = pixelVal(t.color, false)
  if not a or start ~= a.from or stop ~= a.to or repeats ~= a.repeats or dir ~= a.aniDir or tint ~= a.color or t.name ~= a.name then
    emit("T", a and i - 1 or -1, start, stop, repeats, dir, tint, label(t.name))
  end
end

for i, sl in ipairs(active.slices) do
  local a = input.slices and input.slices[i]
  local b = Rectangle(sl.bounds)
  local x = int(b.x, -32768, 32767)
  local y = int(b.y, -32768, 32767)
  local w = int(b.width, 1, 65535)
  local h = int(b.height, 1, 65535)
  local flags = 0
  local cx, cy, cw, ch = 0, 0, 0, 0
  if sl.center then
    flags = bit32.bor(flags, 1)
    local c = Rectangle(sl.center)
    cx, cy, cw, ch = int(c.x, 0, 65535), int(c.y, 0, 65535), int(c.width, 0, 65535), int(c.height, 0, 65535)
  end
  local px, py = 0, 0
  if sl.pivot then
    flags = bit32.bor(flags, 2)
    local p = Point(sl.pivot)
    px, py = int(p.x, -32768, 32767), int(p.y, -32768, 32767)
  end
  if not a or x ~= a.x or y ~= a.y or w ~= a.width or h ~= a.height or flags ~= a.flags or cx ~= a.cx or cy ~= a.cy or cw ~= a.cw or ch ~= a.ch or px ~= a.px or py ~= a.py or sl.name ~= a.name then
    emit("K", a and i - 1 or -1, x, y, w, h, flags, cx, cy, cw, ch, px, py, label(sl.name))
  end
end

for _, c in ipairs(active.cels) do
  if c._curTiles and c._origTiles then
    local tw, th = c.tileWidth, c.tileHeight
    for ty = 0, th - 1 do
      for tx = 0, tw - 1 do
        local idx = ty * tw + tx + 1
        if c._curTiles[idx] ~= c._origTiles[idx] then
          emit("Z", int(c.layer.index, 0, #active.all - 1), int(c.frameNumber, 1, #active.frames) - 1, tx, ty, int(c._curTiles[idx], 0, 0xffffffff))
        end
      end
    end
  else
  local im, a = c.image, old[c]
  local x = int(c.position.x, -32768, 32767)
  local y = int(c.position.y, -32768, 32767)
  assert(im.colorMode == active.colorMode, "cel color mode mismatch")
  local unchangedVirtual = a and a.virtual and next(im.pixelsData) == nil
  local changed = not unchangedVirtual and (
    not a
    or a.virtual
    or x ~= a.x
    or y ~= a.y
    or im.width ~= a.width
    or im.height ~= a.height
    or c.opacity ~= a.opacity
    or celPixelsChanged(im, a.pixels, input.indexed)
  )
  if changed then
    emit("C", int(c.layer.index, 0, #active.all - 1), int(c.frameNumber, 1, #active.frames) - 1, x, y, int(im.width, 1, 65535), int(im.height, 1, 65535), byte(c.opacity))
    local last, n = nil, 0
    for i = 1, im.width * im.height do
      local v = pixelVal(im.pixelsData[i] == nil and im.mask or im.pixelsData[i], input.indexed)
      if last ~= nil and v ~= last then
        emit(n, last)
        n = 0
      end
      last, n = v, n + 1
    end
    emit(n, last)
  end
  end
end

return {
  stdout = string.sub(table.concat(logs, "\n"), 1, maxStdout),
  saveRequested = save,
  plan = table.concat(plan, " "),
  exports = exports,
}
)LUAU";

void pushInputTable(lua_State* L, const doc::Sprite* sprite, const LuauRequest& req)
{
  const bool indexed = sprite->pixelFormat() == doc::IMAGE_INDEXED;
  if (!indexed && sprite->pixelFormat() != doc::IMAGE_RGB)
    throw std::runtime_error("Scripts require RGB or indexed sprites");
  if (int64_t(sprite->width()) * sprite->height() > req.limits.maxImagePixels)
    throw std::runtime_error("Luau requires a canvas of at most 4 Mi pixels");
  if (req.activeFrame < 0 || req.activeFrame >= sprite->totalFrames())
    throw std::runtime_error("Invalid active frame");

  std::vector<doc::Layer*> layers;
  sprite->getLayersList(layers);
  if (req.activeLayer < 0 || req.activeLayer >= int(layers.size()))
    throw std::runtime_error("Invalid active layer");

  lua_newtable(L);

  lua_pushinteger(L, sprite->width());
  lua_setfield(L, -2, "width");
  lua_pushinteger(L, sprite->height());
  lua_setfield(L, -2, "height");
  lua_pushboolean(L, indexed ? 1 : 0);
  lua_setfield(L, -2, "indexed");
  lua_pushinteger(L, indexed ? int(sprite->transparentColor()) : -1);
  lua_setfield(L, -2, "transparentIndex");
  lua_pushlstring(L, req.filename.data(), req.filename.size());
  lua_setfield(L, -2, "name");
  lua_pushinteger(L, req.activeFrame);
  lua_setfield(L, -2, "frame");
  lua_pushinteger(L, req.activeLayer);
  lua_setfield(L, -2, "layer");
  lua_pushinteger(L, int(req.limits.maxStdoutBytes));
  lua_setfield(L, -2, "maxStdoutBytes");
  lua_pushinteger(L, req.limits.maxExports);
  lua_setfield(L, -2, "maxExports");
  lua_pushnumber(L, double(req.limits.maxImagePixels));
  lua_setfield(L, -2, "maxImagePixels");

  // params
  lua_newtable(L);
  for (const auto& [k, v] : req.params)
  {
    lua_pushlstring(L, k.data(), k.size());
    lua_pushlstring(L, v.data(), v.size());
    lua_rawset(L, -3);
  }
  lua_setfield(L, -2, "params");

  // durations
  lua_createtable(L, sprite->totalFrames(), 0);
  for (int f = 0; f < sprite->totalFrames(); ++f)
  {
    lua_pushinteger(L, sprite->frameDuration(f));
    lua_rawseti(L, -2, f + 1);
  }
  lua_setfield(L, -2, "durations");

  // palettes
  lua_newtable(L);
  int palOutIdx = 1;
  for (int f = 0; f < sprite->totalFrames(); ++f)
  {
    const auto* pal = sprite->palette(f);
    if (f > 0 && pal == sprite->palette(f - 1))
      continue;
    lua_createtable(L, pal->size() + 1, 0);
    lua_pushinteger(L, f);
    lua_rawseti(L, -2, 1);
    for (int i = 0; i < pal->size(); ++i)
    {
      lua_pushnumber(L, double(pal->entry(i)));
      lua_rawseti(L, -2, i + 2);
    }
    lua_rawseti(L, -2, palOutIdx++);
  }
  lua_setfield(L, -2, "palettes");

  // layers
  lua_createtable(L, int(layers.size()), 0);
  for (size_t i = 0; i < layers.size(); ++i)
  {
    const doc::Layer* l = layers[i];
    lua_newtable(L);
    lua_pushinteger(L, int(i));
    lua_setfield(L, -2, "index");
    const std::string& nm = l->name();
    lua_pushlstring(L, nm.data(), nm.size());
    lua_setfield(L, -2, "name");
    const char* kind = l->isFolder() ? "group" : "image";
    lua_pushstring(L, kind);
    lua_setfield(L, -2, "kind");
    lua_pushboolean(L, l->isTilemap() ? 1 : 0);
    lua_setfield(L, -2, "isTilemap");
    if (l->isTilemap())
    {
      lua_pushinteger(L, int(static_cast<const doc::LayerTilemap*>(l)->tilesetIndex()));
      lua_setfield(L, -2, "tilesetIndex");
    }
    lua_pushboolean(L, l->isVisible() ? 1 : 0);
    lua_setfield(L, -2, "visible");
    lua_pushboolean(L, l->isEditable() ? 1 : 0);
    lua_setfield(L, -2, "editable");
    const int opacity = l->isImage() ? static_cast<const doc::LayerImage*>(l)->opacity()
                                     : static_cast<const doc::LayerFolder*>(l)->opacity();
    lua_pushinteger(L, opacity);
    lua_setfield(L, -2, "opacity");
    const std::string blend =
        l->isImage() ? doc::blend_mode_to_string(static_cast<const doc::LayerImage*>(l)->blendMode()) : "normal";
    lua_pushlstring(L, blend.data(), blend.size());
    lua_setfield(L, -2, "blendMode");
    const int parentIdx = (l->parent() && l->parent() != sprite->folder())
                              ? int(sprite->layerToIndex(l->parent()))
                              : -1;
    lua_pushinteger(L, parentIdx);
    lua_setfield(L, -2, "parentIndex");
    lua_rawseti(L, -2, int(i) + 1);
  }
  lua_setfield(L, -2, "layers");

  // tags
  lua_newtable(L);
  int tagIdx = 1;
  for (const auto* t : sprite->frameTags())
  {
    lua_newtable(L);
    lua_pushinteger(L, int(t->fromFrame()));
    lua_setfield(L, -2, "from");
    lua_pushinteger(L, int(t->toFrame()));
    lua_setfield(L, -2, "to");
    lua_pushinteger(L, int(t->repeat()));
    lua_setfield(L, -2, "repeats");
    lua_pushinteger(L, int(t->aniDir()));
    lua_setfield(L, -2, "aniDir");
    lua_pushnumber(L, double(t->color()));
    lua_setfield(L, -2, "color");
    const std::string& nm = t->name();
    lua_pushlstring(L, nm.data(), nm.size());
    lua_setfield(L, -2, "name");
    lua_rawseti(L, -2, tagIdx++);
  }
  lua_setfield(L, -2, "tags");

  // slices
  lua_newtable(L);
  int sliceIdx = 1;
  for (const auto& s : sprite->slices())
  {
    lua_newtable(L);
    lua_pushlstring(L, s.name.data(), s.name.size());
    lua_setfield(L, -2, "name");
    lua_pushinteger(L, int(s.flags));
    lua_setfield(L, -2, "flags");
    doc::SliceKey k{};
    if (!s.keys.empty())
      k = s.keys.front();
    lua_pushinteger(L, k.x);
    lua_setfield(L, -2, "x");
    lua_pushinteger(L, k.y);
    lua_setfield(L, -2, "y");
    lua_pushinteger(L, int(k.width));
    lua_setfield(L, -2, "width");
    lua_pushinteger(L, int(k.height));
    lua_setfield(L, -2, "height");
    lua_pushinteger(L, int(k.center[0]));
    lua_setfield(L, -2, "cx");
    lua_pushinteger(L, int(k.center[1]));
    lua_setfield(L, -2, "cy");
    lua_pushinteger(L, int(k.center[2]));
    lua_setfield(L, -2, "cw");
    lua_pushinteger(L, int(k.center[3]));
    lua_setfield(L, -2, "ch");
    lua_pushinteger(L, k.pivot[0]);
    lua_setfield(L, -2, "px");
    lua_pushinteger(L, k.pivot[1]);
    lua_setfield(L, -2, "py");
    lua_rawseti(L, -2, sliceIdx++);
  }
  lua_setfield(L, -2, "slices");

  // cels (direct binary Luau buffer — zero hex encoding!)
  lua_newtable(L);
  int celOutIdx = 1;
  int64_t pixelBudget = req.limits.maxImagePixels;
  for (const auto* layer : layers)
  {
    if (!layer->isImage())
      continue;
    const int li = int(sprite->layerToIndex(layer));
    for (int f = 0; f < sprite->totalFrames(); ++f)
    {
      const auto cel = layer->cel(f);
      if (!cel || !cel->image())
        continue;
      const doc::Image* img = cel->image();
      const int64_t total = int64_t(img->width()) * img->height();
      if ((pixelBudget -= total) < 0)
        throw std::runtime_error("Luau snapshot exceeds 4 Mi pixels");

      lua_newtable(L);
      lua_pushinteger(L, li);
      lua_setfield(L, -2, "layer");
      lua_pushinteger(L, f);
      lua_setfield(L, -2, "frame");
      lua_pushinteger(L, cel->x());
      lua_setfield(L, -2, "x");
      lua_pushinteger(L, cel->y());
      lua_setfield(L, -2, "y");
      lua_pushinteger(L, img->width());
      lua_setfield(L, -2, "width");
      lua_pushinteger(L, img->height());
      lua_setfield(L, -2, "height");
      lua_pushinteger(L, cel->opacity());
      lua_setfield(L, -2, "opacity");

      const size_t byteLen = size_t(total) * (indexed ? 1u : 4u);
      auto* dst = static_cast<uint8_t*>(lua_newbuffer(L, byteLen));
      if (indexed)
      {
        size_t off = 0;
        for (int y = 0; y < img->height(); ++y)
          for (int x = 0; x < img->width(); ++x)
            dst[off++] = static_cast<uint8_t>(img->getPixel(x, y));
      }
      else
      {
        size_t off = 0;
        for (int y = 0; y < img->height(); ++y)
          for (int x = 0; x < img->width(); ++x)
          {
            const uint32_t c = static_cast<uint32_t>(img->getPixel(x, y));
            std::memcpy(dst + off, &c, 4);
            off += 4;
          }
      }
      lua_setfield(L, -2, "pixels");
      if (cel->data() && cel->data()->hasTilemapData())
      {
        const auto& td = *cel->data()->tilemapData();
        lua_newtable(L);
        lua_pushinteger(L, td.width);
        lua_setfield(L, -2, "width");
        lua_pushinteger(L, td.height);
        lua_setfield(L, -2, "height");
        const size_t tBytes = size_t(td.width) * size_t(td.height) * 4u;
        auto* tDst = static_cast<uint8_t*>(lua_newbuffer(L, tBytes));
        for (size_t ti = 0; ti < size_t(td.width) * size_t(td.height); ++ti)
        {
          const uint32_t tv = ti < td.tiles.size() ? td.tiles[ti] : 0u;
          std::memcpy(tDst + ti * 4u, &tv, 4u);
        }
        lua_setfield(L, -2, "tiles");
        lua_setfield(L, -2, "tilemap");
      }
      lua_rawseti(L, -2, celOutIdx++);
    }
  }
  lua_setfield(L, -2, "cels");
}
} // namespace

LuauResult runLuauDrawingScript(const doc::Sprite* sprite, const LuauRequest& request)
{
  if (!sprite)
    throw std::runtime_error("No active sprite");
  if (request.source.empty() || request.source.size() > request.limits.maxSourceBytes)
    throw std::runtime_error("Invalid Luau source size");

  BudgetState budget;
  budget.limits = request.limits;
  budget.startTime = std::chrono::steady_clock::now();
  budget.deadline = budget.startTime + std::chrono::milliseconds(request.limits.maxWallMs);

  std::unique_ptr<lua_State, decltype(&lua_close)> state(lua_newstate(budgetedAlloc, &budget), &lua_close);
  if (!state)
    throw std::runtime_error("Luau memory limit exceeded");
  lua_State* L = state.get();

  lua_setthreaddata(L, &budget);
  lua_callbacks(L)->interrupt = budgetedInterrupt;

  luaL_openlibs(L);
  // Strip any host/OS/debug globals before sandboxing.
  for (const char* forbidden : {"os", "io", "debug", "coroutine", "collectgarbage", "dofile", "loadfile"})
  {
    lua_pushnil(L);
    lua_setglobal(L, forbidden);
  }
  // Expose the host-only exec helper before freezing globals.
  lua_pushcfunction(L, l_execUserLuau, "__besprited_exec");
  lua_setglobal(L, "__besprited_exec");
  luaL_sandbox(L);

  lua_CompileOptions hostOpts{};
  hostOpts.optimizationLevel = 1;
  hostOpts.debugLevel = 1;
  size_t hostBcLen = 0;
  char* hostBc = luau_compile(kLuauDrawingRuntime, std::strlen(kLuauDrawingRuntime), &hostOpts, &hostBcLen);
  if (!hostBc)
    throw std::runtime_error("Failed to compile embedded Luau drawing runtime");
  const int hostLoadRc = luau_load(L, "@drawing.luau", hostBc, hostBcLen, 0);
  std::free(hostBc);
  if (hostLoadRc != 0)
  {
    const char* err = lua_tostring(L, -1);
    throw std::runtime_error(err ? err : "Failed to load embedded Luau drawing runtime");
  }

  // Push (input, source) arguments to the host runtime chunk.
  pushInputTable(L, sprite, request);
  lua_pushlstring(L, request.source.data(), request.source.size());

  const int rc = lua_pcall(L, 2, 1, 0);
  const auto elapsed =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - budget.startTime)
          .count();
  if (rc != 0)
  {
    if (budget.memoryExceeded)
      throw std::runtime_error("Luau memory limit exceeded");
    if (budget.tickExceeded)
      throw std::runtime_error("Luau instruction budget exceeded");
    if (budget.timeExceeded)
      throw std::runtime_error("Luau time limit exceeded");
    const char* err = lua_tostring(L, -1);
    std::string msg = err ? std::string(err) : "Luau execution failed";
    if (msg.size() > 2048)
      msg.resize(2048);
    throw std::runtime_error(msg);
  }

  if (!lua_istable(L, -1))
    throw std::runtime_error("Invalid Luau runtime result");

  LuauResult out;
  out.stats.memoryPeakBytes = budget.peakBytes;
  out.stats.interruptTicks = budget.ticks;
  out.stats.elapsedMs = elapsed;

  lua_getfield(L, -1, "stdout");
  if (lua_isstring(L, -1))
  {
    size_t len = 0;
    const char* s = lua_tolstring(L, -1, &len);
    out.stdoutText.assign(s, std::min(len, request.limits.maxStdoutBytes));
  }
  lua_pop(L, 1);

  lua_getfield(L, -1, "saveRequested");
  out.saveRequested = lua_toboolean(L, -1) != 0;
  lua_pop(L, 1);

  lua_getfield(L, -1, "plan");
  if (lua_isstring(L, -1))
  {
    size_t len = 0;
    const char* s = lua_tolstring(L, -1, &len);
    if (len > request.limits.maxPlanBytes)
      throw std::runtime_error("Luau command stream exceeds 1.9 MB budget");
    out.plan.assign(s, len);
  }
  lua_pop(L, 1);

  lua_getfield(L, -1, "exports");
  if (lua_istable(L, -1))
  {
    const int n = lua_objlen(L, -1);
    for (int i = 1; i <= n && i <= request.limits.maxExports; ++i)
    {
      lua_rawgeti(L, -1, i);
      if (lua_istable(L, -1))
      {
        LuauExportImage exp;
        lua_getfield(L, -1, "width");
        exp.width = int(lua_tointeger(L, -1));
        lua_pop(L, 1);
        lua_getfield(L, -1, "height");
        exp.height = int(lua_tointeger(L, -1));
        lua_pop(L, 1);
        lua_getfield(L, -1, "bytes");
        size_t blen = 0;
        const char* bptr = lua_tolstring(L, -1, &blen);
        if (bptr && blen == size_t(exp.width) * size_t(exp.height) * 4u)
          exp.rgba.assign(reinterpret_cast<const uint8_t*>(bptr), reinterpret_cast<const uint8_t*>(bptr) + blen);
        lua_pop(L, 1);
        out.exports.push_back(std::move(exp));
      }
      lua_pop(L, 1);
    }
  }
  lua_pop(L, 1);

  return out;
}
} // namespace app
