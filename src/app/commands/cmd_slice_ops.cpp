// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "app/cmd/slice_cmds.h"
#include "app/commands/command.h"
#include "app/commands/params.h"
#include "app/context_access.h"
#include "app/transaction.h"
#include "doc/slice.h"
#include "doc/sprite.h"

#include <algorithm>
#include <memory>
#include <optional>
#include <string>

namespace app
{
namespace
{
std::optional<size_t> findSliceIndex(const doc::Sprite* sprite, const std::string& name, int indexParam)
{
  if (!sprite)
    return std::nullopt;
  const auto& slices = sprite->slices();
  if (indexParam >= 0 && static_cast<size_t>(indexParam) < slices.size())
    return static_cast<size_t>(indexParam);
  if (!name.empty())
  {
    for (size_t i = 0; i < slices.size(); ++i)
      if (slices[i].name == name)
        return i;
  }
  if (!slices.empty() && name.empty() && indexParam < 0)
    return slices.size() - 1;
  return std::nullopt;
}

struct SliceGeometryParams
{
  int frame = -1;
  bool hasBounds = false;
  int x = 0, y = 0, w = 0, h = 0;
  bool hasCenter = false;
  int cx = 0, cy = 0, cw = 0, ch = 0;
  bool hasPivot = false;
  int px = 0, py = 0;

  void load(const Params& params)
  {
    frame = params.has_param("frame") ? params.get_as<int>("frame") : -1;
    hasBounds =
        params.has_param("x") || params.has_param("y") || params.has_param("width") || params.has_param("height");
    x = params.has_param("x") ? params.get_as<int>("x") : 0;
    y = params.has_param("y") ? params.get_as<int>("y") : 0;
    w = params.has_param("width") ? params.get_as<int>("width") : 0;
    h = params.has_param("height") ? params.get_as<int>("height") : 0;
    hasCenter = params.has_param("centerWidth") && params.has_param("centerHeight");
    if (hasCenter)
    {
      cx = params.has_param("centerX") ? params.get_as<int>("centerX") : 0;
      cy = params.has_param("centerY") ? params.get_as<int>("centerY") : 0;
      cw = params.get_as<int>("centerWidth");
      ch = params.get_as<int>("centerHeight");
    }
    hasPivot = params.has_param("pivotX") || params.has_param("pivotY");
    if (hasPivot)
    {
      px = params.has_param("pivotX") ? params.get_as<int>("pivotX") : 0;
      py = params.has_param("pivotY") ? params.get_as<int>("pivotY") : 0;
    }
  }

  bool hasAny() const { return hasBounds || hasCenter || hasPivot; }

  void applyTo(doc::SliceKey& key, uint32_t& flags, bool forceBounds, const doc::Sprite* sprite) const
  {
    if (forceBounds || hasBounds)
    {
      key.x = x;
      key.y = y;
      if (w > 0)
        key.width = static_cast<uint32_t>(w);
      else if (forceBounds)
        key.width = static_cast<uint32_t>(sprite->width());
      if (h > 0)
        key.height = static_cast<uint32_t>(h);
      else if (forceBounds)
        key.height = static_cast<uint32_t>(sprite->height());
    }
    if (hasCenter)
    {
      flags |= 1u;
      key.center = {static_cast<uint32_t>(std::max(0, cx)), static_cast<uint32_t>(std::max(0, cy)),
                    static_cast<uint32_t>(std::max(0, cw)), static_cast<uint32_t>(std::max(0, ch))};
    }
    if (hasPivot)
    {
      flags |= 2u;
      key.pivot = {px, py};
    }
  }
};

class SliceCommandBase : public Command
{
public:
  using Command::Command;

protected:
  bool onEnabled(Context* ctx) override { return ctx->checkFlags(ContextFlags::ActiveDocumentIsWritable); }
  void loadTarget(const Params& params)
  {
    m_name = params.get("name");
    m_index = params.has_param("index") ? params.get_as<int>("index") : -1;
  }

  std::string m_name;
  int m_index = -1;
};
} // namespace

class NewSliceCommand : public SliceCommandBase
{
public:
  NewSliceCommand()
    : SliceCommandBase("NewSlice", "New Slice", CmdRecordableFlag)
  {
  }

protected:
  void onLoadParams(const Params& params) override
  {
    m_name = params.get("name");
    m_geom.load(params);
  }

  void onExecute(Context* ctx) override
  {
    ContextWriter writer(ctx);
    doc::Sprite* sprite = writer.sprite();
    if (!sprite)
      return;

    doc::Slice s;
    s.name = m_name.empty() ? ("Slice " + std::to_string(sprite->slices().size() + 1)) : m_name;
    s.flags = 0u;
    s.reserved = 0u;

    doc::SliceKey key{};
    key.frame = static_cast<uint32_t>(m_geom.frame >= 0 ? m_geom.frame : int(writer.frame()));
    m_geom.applyTo(key, s.flags, true, sprite);
    s.keys.push_back(key);

    Transaction tx(writer.context(), "New Slice", ModifyDocument);
    tx.execute(new cmd::AddSlice(sprite, std::move(s)));
    tx.commit();
  }

private:
  SliceGeometryParams m_geom;
};

class DuplicateSliceCommand : public SliceCommandBase
{
public:
  DuplicateSliceCommand()
    : SliceCommandBase("DuplicateSlice", "Duplicate Slice", CmdRecordableFlag)
  {
  }

protected:
  void onLoadParams(const Params& params) override { loadTarget(params); }

  void onExecute(Context* ctx) override
  {
    ContextWriter writer(ctx);
    doc::Sprite* sprite = writer.sprite();
    auto idx = findSliceIndex(sprite, m_name, m_index);
    if (!idx.has_value())
      return;
    doc::Slice copy = sprite->slices()[*idx];
    copy.name += " Copy";
    Transaction tx(writer.context(), "Duplicate Slice", ModifyDocument);
    tx.execute(new cmd::AddSlice(sprite, std::move(copy), *idx + 1));
    tx.commit();
  }
};

class RemoveSliceCommand : public SliceCommandBase
{
public:
  RemoveSliceCommand()
    : SliceCommandBase("RemoveSlice", "Remove Slice", CmdRecordableFlag)
  {
  }

protected:
  void onLoadParams(const Params& params) override { loadTarget(params); }

  void onExecute(Context* ctx) override
  {
    ContextWriter writer(ctx);
    doc::Sprite* sprite = writer.sprite();
    auto idx = findSliceIndex(sprite, m_name, m_index);
    if (!idx.has_value())
      return;
    Transaction tx(writer.context(), "Remove Slice", ModifyDocument);
    tx.execute(new cmd::RemoveSlice(sprite, *idx));
    tx.commit();
  }
};

class SlicePropertiesCommand : public SliceCommandBase
{
public:
  SlicePropertiesCommand()
    : SliceCommandBase("SliceProperties", "Slice Properties", CmdRecordableFlag)
  {
  }

protected:
  void onLoadParams(const Params& params) override
  {
    loadTarget(params);
    m_newName = params.get("newName");
    m_geom.load(params);
  }

  void onExecute(Context* ctx) override
  {
    ContextWriter writer(ctx);
    doc::Sprite* sprite = writer.sprite();
    auto idx = findSliceIndex(sprite, m_name, m_index);
    if (!idx.has_value())
      return;

    const doc::Slice& cur = sprite->slices()[*idx];
    Transaction tx(writer.context(), "Slice Properties", ModifyDocument);
    if (!m_newName.empty() && m_newName != cur.name)
      tx.execute(new cmd::SetSliceName(sprite, *idx, m_newName));

    if (m_geom.hasAny())
    {
      const uint32_t frame = static_cast<uint32_t>(m_geom.frame >= 0 ? m_geom.frame : int(writer.frame()));
      doc::SliceKey key{};
      if (!cur.keys.empty())
      {
        key = cur.keys.front();
        for (const auto& k : cur.keys)
          if (k.frame == frame)
            key = k;
      }
      key.frame = frame;
      uint32_t flags = cur.flags;
      m_geom.applyTo(key, flags, false, sprite);
      tx.execute(new cmd::SetSliceKey(sprite, *idx, key, flags));
    }
    tx.commit();
  }

private:
  std::string m_newName;
  SliceGeometryParams m_geom;
};

std::unique_ptr<Command> CommandFactory::createNewSliceCommand()
{
  return std::make_unique<NewSliceCommand>();
}

std::unique_ptr<Command> CommandFactory::createDuplicateSliceCommand()
{
  return std::make_unique<DuplicateSliceCommand>();
}

std::unique_ptr<Command> CommandFactory::createRemoveSliceCommand()
{
  return std::make_unique<RemoveSliceCommand>();
}

std::unique_ptr<Command> CommandFactory::createSlicePropertiesCommand()
{
  return std::make_unique<SlicePropertiesCommand>();
}

} // namespace app
