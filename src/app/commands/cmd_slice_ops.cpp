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
} // namespace

class NewSliceCommand : public Command
{
public:
  NewSliceCommand()
    : Command("NewSlice", "New Slice", CmdRecordableFlag)
  {
  }

protected:
  void onLoadParams(const Params& params) override
  {
    m_name = params.get("name");
    m_x = params.has_param("x") ? params.get_as<int>("x") : 0;
    m_y = params.has_param("y") ? params.get_as<int>("y") : 0;
    m_w = params.has_param("width") ? params.get_as<int>("width") : 0;
    m_h = params.has_param("height") ? params.get_as<int>("height") : 0;
    m_frame = params.has_param("frame") ? params.get_as<int>("frame") : -1;
    m_hasCenter = params.has_param("centerWidth") && params.has_param("centerHeight");
    if (m_hasCenter)
    {
      m_cx = params.has_param("centerX") ? params.get_as<int>("centerX") : 0;
      m_cy = params.has_param("centerY") ? params.get_as<int>("centerY") : 0;
      m_cw = params.get_as<int>("centerWidth");
      m_ch = params.get_as<int>("centerHeight");
    }
    m_hasPivot = params.has_param("pivotX") || params.has_param("pivotY");
    if (m_hasPivot)
    {
      m_px = params.has_param("pivotX") ? params.get_as<int>("pivotX") : 0;
      m_py = params.has_param("pivotY") ? params.get_as<int>("pivotY") : 0;
    }
  }

  bool onEnabled(Context* ctx) override
  {
    return ctx->checkFlags(ContextFlags::ActiveDocumentIsWritable);
  }

  void onExecute(Context* ctx) override
  {
    ContextWriter writer(ctx);
    doc::Sprite* sprite = writer.sprite();
    if (!sprite)
      return;

    doc::Slice s;
    s.name = m_name.empty() ? ("Slice " + std::to_string(sprite->slices().size() + 1)) : m_name;
    s.flags = (m_hasCenter ? 1u : 0u) | (m_hasPivot ? 2u : 0u);
    s.reserved = 0u;

    doc::SliceKey key;
    key.frame = static_cast<uint32_t>(m_frame >= 0 ? m_frame : int(writer.frame()));
    key.x = m_x;
    key.y = m_y;
    key.width = static_cast<uint32_t>(m_w > 0 ? m_w : sprite->width());
    key.height = static_cast<uint32_t>(m_h > 0 ? m_h : sprite->height());
    if (m_hasCenter)
      key.center = {static_cast<uint32_t>(std::max(0, m_cx)), static_cast<uint32_t>(std::max(0, m_cy)),
                    static_cast<uint32_t>(std::max(0, m_cw)), static_cast<uint32_t>(std::max(0, m_ch))};
    if (m_hasPivot)
      key.pivot = {m_px, m_py};
    s.keys.push_back(key);

    Transaction tx(writer.context(), "New Slice", ModifyDocument);
    tx.execute(new cmd::AddSlice(sprite, std::move(s)));
    tx.commit();
  }

private:
  std::string m_name;
  int m_x = 0, m_y = 0, m_w = 0, m_h = 0, m_frame = -1;
  bool m_hasCenter = false;
  int m_cx = 0, m_cy = 0, m_cw = 0, m_ch = 0;
  bool m_hasPivot = false;
  int m_px = 0, m_py = 0;
};

class DuplicateSliceCommand : public Command
{
public:
  DuplicateSliceCommand()
    : Command("DuplicateSlice", "Duplicate Slice", CmdRecordableFlag)
  {
  }

protected:
  void onLoadParams(const Params& params) override
  {
    m_name = params.get("name");
    m_index = params.has_param("index") ? params.get_as<int>("index") : -1;
  }

  bool onEnabled(Context* ctx) override
  {
    return ctx->checkFlags(ContextFlags::ActiveDocumentIsWritable);
  }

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

private:
  std::string m_name;
  int m_index = -1;
};

class RemoveSliceCommand : public Command
{
public:
  RemoveSliceCommand()
    : Command("RemoveSlice", "Remove Slice", CmdRecordableFlag)
  {
  }

protected:
  void onLoadParams(const Params& params) override
  {
    m_name = params.get("name");
    m_index = params.has_param("index") ? params.get_as<int>("index") : -1;
  }

  bool onEnabled(Context* ctx) override
  {
    return ctx->checkFlags(ContextFlags::ActiveDocumentIsWritable);
  }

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

private:
  std::string m_name;
  int m_index = -1;
};

class SlicePropertiesCommand : public Command
{
public:
  SlicePropertiesCommand()
    : Command("SliceProperties", "Slice Properties", CmdRecordableFlag)
  {
  }

protected:
  void onLoadParams(const Params& params) override
  {
    m_name = params.get("name");
    m_newName = params.get("newName");
    m_index = params.has_param("index") ? params.get_as<int>("index") : -1;
    m_frame = params.has_param("frame") ? params.get_as<int>("frame") : -1;
    m_hasBounds = params.has_param("x") || params.has_param("y") || params.has_param("width") || params.has_param("height");
    m_x = params.has_param("x") ? params.get_as<int>("x") : 0;
    m_y = params.has_param("y") ? params.get_as<int>("y") : 0;
    m_w = params.has_param("width") ? params.get_as<int>("width") : 0;
    m_h = params.has_param("height") ? params.get_as<int>("height") : 0;
    m_hasCenter = params.has_param("centerWidth") && params.has_param("centerHeight");
    if (m_hasCenter)
    {
      m_cx = params.has_param("centerX") ? params.get_as<int>("centerX") : 0;
      m_cy = params.has_param("centerY") ? params.get_as<int>("centerY") : 0;
      m_cw = params.get_as<int>("centerWidth");
      m_ch = params.get_as<int>("centerHeight");
    }
    m_hasPivot = params.has_param("pivotX") || params.has_param("pivotY");
    if (m_hasPivot)
    {
      m_px = params.has_param("pivotX") ? params.get_as<int>("pivotX") : 0;
      m_py = params.has_param("pivotY") ? params.get_as<int>("pivotY") : 0;
    }
  }

  bool onEnabled(Context* ctx) override
  {
    return ctx->checkFlags(ContextFlags::ActiveDocumentIsWritable);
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

    if (m_hasBounds || m_hasCenter || m_hasPivot)
    {
      const uint32_t frame = static_cast<uint32_t>(m_frame >= 0 ? m_frame : int(writer.frame()));
      doc::SliceKey key{};
      key.frame = frame;
      if (!cur.keys.empty())
      {
        key = cur.keys.front();
        key.frame = frame;
        for (const auto& k : cur.keys)
          if (k.frame == frame)
            key = k;
      }
      if (m_hasBounds)
      {
        key.x = m_x;
        key.y = m_y;
        if (m_w > 0)
          key.width = static_cast<uint32_t>(m_w);
        if (m_h > 0)
          key.height = static_cast<uint32_t>(m_h);
      }
      uint32_t flags = cur.flags;
      if (m_hasCenter)
      {
        flags |= 1u;
        key.center = {static_cast<uint32_t>(std::max(0, m_cx)), static_cast<uint32_t>(std::max(0, m_cy)),
                      static_cast<uint32_t>(std::max(0, m_cw)), static_cast<uint32_t>(std::max(0, m_ch))};
      }
      if (m_hasPivot)
      {
        flags |= 2u;
        key.pivot = {m_px, m_py};
      }
      tx.execute(new cmd::SetSliceKey(sprite, *idx, key, flags));
    }
    tx.commit();
  }

private:
  std::string m_name;
  std::string m_newName;
  int m_index = -1;
  int m_frame = -1;
  bool m_hasBounds = false;
  int m_x = 0, m_y = 0, m_w = 0, m_h = 0;
  bool m_hasCenter = false;
  int m_cx = 0, m_cy = 0, m_cw = 0, m_ch = 0;
  bool m_hasPivot = false;
  int m_px = 0, m_py = 0;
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
