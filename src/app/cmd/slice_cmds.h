// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#pragma once

#include "app/cmd.h"
#include "app/cmd/with_sprite.h"
#include "doc/slice.h"

#include <cstddef>
#include <optional>
#include <string>

namespace app::cmd
{
using namespace doc;

class AddSlice : public Cmd,
                 public WithSprite
{
public:
  AddSlice(const Sprite* sprite, Slice slice, size_t insertIndex = size_t(-1));

protected:
  void onExecute() override;
  void onUndo() override;
  size_t onMemSize() const override { return sizeof(*this) + m_slice.name.size(); }

private:
  Slice m_slice;
  size_t m_index;
};

class RemoveSlice : public Cmd,
                    public WithSprite
{
public:
  RemoveSlice(const Sprite* sprite, size_t index);

protected:
  void onExecute() override;
  void onUndo() override;
  size_t onMemSize() const override { return sizeof(*this) + m_removed.name.size(); }

private:
  size_t m_index;
  Slice m_removed;
};

class SetSliceName : public Cmd,
                     public WithSprite
{
public:
  SetSliceName(const Sprite* sprite, size_t index, std::string newName);

protected:
  void onExecute() override;
  void onUndo() override;
  size_t onMemSize() const override { return sizeof(*this) + m_oldName.size() + m_newName.size(); }

private:
  size_t m_index;
  std::string m_oldName;
  std::string m_newName;
};

class SetSliceKey : public Cmd,
                    public WithSprite
{
public:
  SetSliceKey(const Sprite* sprite, size_t sliceIndex, const SliceKey& key,
              std::optional<uint32_t> newFlags = std::nullopt);

protected:
  void onExecute() override;
  void onUndo() override;
  size_t onMemSize() const override { return sizeof(*this); }

private:
  size_t m_sliceIndex;
  SliceKey m_newKey;
  std::optional<SliceKey> m_oldKey;
  bool m_inserted = false;
  uint32_t m_oldFlags = 0;
  std::optional<uint32_t> m_newFlags;
};

} // namespace app::cmd
