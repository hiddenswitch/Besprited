// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#pragma once

#include "app/cmd.h"
#include "app/cmd/with_cel.h"
#include "app/cmd/with_layer.h"
#include "doc/cel.h"
#include "doc/layer.h"
#include "gfx/rect.h"

#include <cstdint>
#include <optional>

namespace app::cmd
{

class SetCelZIndex : public Cmd, public WithCel
{
public:
  SetCelZIndex(const std::shared_ptr<doc::Cel>& cel, int16_t zIndex)
    : WithCel(cel)
    , m_oldZ(cel->zIndex())
    , m_newZ(zIndex)
  {
  }

protected:
  void onExecute() override { cel()->setZIndex(m_newZ); }
  void onUndo() override { cel()->setZIndex(m_oldZ); }
  size_t onMemSize() const override { return sizeof(*this); }

private:
  int16_t m_oldZ;
  int16_t m_newZ;
};

class SetCelPreciseBounds : public Cmd, public WithCel
{
public:
  SetCelPreciseBounds(const std::shared_ptr<doc::Cel>& cel, std::optional<gfx::RectF> bounds)
    : WithCel(cel)
    , m_oldBounds(cel->data()->preciseBounds())
    , m_newBounds(bounds)
  {
  }

protected:
  void onExecute() override
  {
    if (m_newBounds)
      cel()->data()->setPreciseBounds(*m_newBounds);
    else
      cel()->data()->clearPreciseBounds();
  }
  void onUndo() override
  {
    if (m_oldBounds)
      cel()->data()->setPreciseBounds(*m_oldBounds);
    else
      cel()->data()->clearPreciseBounds();
  }
  size_t onMemSize() const override { return sizeof(*this); }

private:
  std::optional<gfx::RectF> m_oldBounds;
  std::optional<gfx::RectF> m_newBounds;
};

class SetLayerReference : public Cmd, public WithLayer
{
public:
  SetLayerReference(doc::Layer* layer, bool state)
    : WithLayer(layer)
    , m_oldState(layer->isReference())
    , m_newState(state)
  {
  }

protected:
  void onExecute() override { layer()->setReference(m_newState); }
  void onUndo() override { layer()->setReference(m_oldState); }
  size_t onMemSize() const override { return sizeof(*this); }

private:
  bool m_oldState;
  bool m_newState;
};

} // namespace app::cmd
