// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#pragma once

#include "ui/event.h"
#include "ui/combobox.h"
#include "ui/grid.h"
#include "ui/label.h"
#include "ui/popup_window.h"
#include "ui/slider.h"

namespace app
{

// Brush Dynamics configuration popover (Pressure / Velocity / Static for Size, Angle, Color).
class DynamicsPopup : public ui::PopupWindow
{
public:
  DynamicsPopup();

  void syncFromOptions();

private:
  void onChanged();

  ui::Grid m_grid;
  ui::ComboBox m_sizeSensor;
  ui::ComboBox m_angleSensor;
  ui::ComboBox m_gradientSensor;
  ui::Slider m_minSize;
  ui::Slider m_maxSize;
  ui::Slider m_minAngle;
  ui::Slider m_maxAngle;
};

} // namespace app
