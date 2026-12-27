// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "app/cmd/slice_cmds.h"

#include "doc/sprite.h"

#include <algorithm>

namespace app::cmd
{
using namespace doc;

AddSlice::AddSlice(const Sprite* sprite, Slice slice, size_t insertIndex)
  : WithSprite(sprite)
  , m_slice(std::move(slice))
  , m_index(insertIndex)
{
}

void AddSlice::onExecute()
{
  auto& slices = sprite()->slices();
  if (m_index > slices.size())
    m_index = slices.size();
  slices.insert(slices.begin() + static_cast<std::ptrdiff_t>(m_index), m_slice);
  sprite()->incrementVersion();
}

void AddSlice::onUndo()
{
  auto& slices = sprite()->slices();
  if (m_index < slices.size())
    slices.erase(slices.begin() + static_cast<std::ptrdiff_t>(m_index));
  sprite()->incrementVersion();
}

RemoveSlice::RemoveSlice(const Sprite* sprite, size_t index)
  : WithSprite(sprite)
  , m_index(index)
{
}

void RemoveSlice::onExecute()
{
  auto& slices = sprite()->slices();
  if (m_index < slices.size())
  {
    m_removed = slices[m_index];
    slices.erase(slices.begin() + static_cast<std::ptrdiff_t>(m_index));
    sprite()->incrementVersion();
  }
}

void RemoveSlice::onUndo()
{
  auto& slices = sprite()->slices();
  const size_t pos = std::min(m_index, slices.size());
  slices.insert(slices.begin() + static_cast<std::ptrdiff_t>(pos), m_removed);
  sprite()->incrementVersion();
}

SetSliceName::SetSliceName(const Sprite* sprite, size_t index, std::string newName)
  : WithSprite(sprite)
  , m_index(index)
  , m_newName(std::move(newName))
{
  if (sprite && index < sprite->slices().size())
    m_oldName = sprite->slices()[index].name;
}

void SetSliceName::onExecute()
{
  auto& slices = sprite()->slices();
  if (m_index < slices.size())
  {
    m_oldName = slices[m_index].name;
    slices[m_index].name = m_newName;
    sprite()->incrementVersion();
  }
}

void SetSliceName::onUndo()
{
  auto& slices = sprite()->slices();
  if (m_index < slices.size())
  {
    slices[m_index].name = m_oldName;
    sprite()->incrementVersion();
  }
}

SetSliceKey::SetSliceKey(const Sprite* sprite, size_t sliceIndex, const SliceKey& key,
                         std::optional<uint32_t> newFlags)
  : WithSprite(sprite)
  , m_sliceIndex(sliceIndex)
  , m_newKey(key)
  , m_newFlags(newFlags)
{
}

void SetSliceKey::onExecute()
{
  auto& slices = sprite()->slices();
  if (m_sliceIndex >= slices.size())
    return;
  auto& s = slices[m_sliceIndex];
  m_oldFlags = s.flags;
  if (m_newFlags.has_value())
    s.flags = *m_newFlags;

  m_oldKey.reset();
  m_inserted = false;
  for (auto& k : s.keys)
  {
    if (k.frame == m_newKey.frame)
    {
      m_oldKey = k;
      k = m_newKey;
      sprite()->incrementVersion();
      return;
    }
  }
  auto it = std::lower_bound(s.keys.begin(), s.keys.end(), m_newKey.frame,
                             [](const SliceKey& a, uint32_t f) { return a.frame < f; });
  s.keys.insert(it, m_newKey);
  m_inserted = true;
  sprite()->incrementVersion();
}

void SetSliceKey::onUndo()
{
  auto& slices = sprite()->slices();
  if (m_sliceIndex >= slices.size())
    return;
  auto& s = slices[m_sliceIndex];
  s.flags = m_oldFlags;
  if (m_inserted)
  {
    s.keys.erase(std::remove_if(s.keys.begin(), s.keys.end(),
                                [this](const SliceKey& k) { return k.frame == m_newKey.frame; }),
                 s.keys.end());
  }
  else if (m_oldKey.has_value())
  {
    for (auto& k : s.keys)
    {
      if (k.frame == m_newKey.frame)
      {
        k = *m_oldKey;
        break;
      }
    }
  }
  sprite()->incrementVersion();
}

} // namespace app::cmd
