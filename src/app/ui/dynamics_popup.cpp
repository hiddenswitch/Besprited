// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "app/ui/dynamics_popup.h"

#include "app/tools/dynamics.h"
#include "base/bind.h"

namespace app
{

namespace
{
void fillSensorCombo(ui::ComboBox& cb)
{
  cb.addItem("Static");
  cb.addItem("Pressure");
  cb.addItem("Velocity");
}

doc::DynamicSensor indexToSensor(int idx)
{
  if (idx == 1)
    return doc::DynamicSensor::Pressure;
  if (idx == 2)
    return doc::DynamicSensor::Velocity;
  return doc::DynamicSensor::Static;
}

int sensorToIndex(doc::DynamicSensor s)
{
  if (s == doc::DynamicSensor::Pressure)
    return 1;
  if (s == doc::DynamicSensor::Velocity)
    return 2;
  return 0;
}
} // namespace

DynamicsPopup::DynamicsPopup()
  : ui::PopupWindow("Brush Dynamics", ClickBehavior::CloseOnClickInOtherWindow)
  , m_grid(2, false)
  , m_minSize(1, 64, 1)
  , m_maxSize(1, 64, 16)
  , m_minAngle(-180, 180, 0)
  , m_maxAngle(-180, 180, 180)
{
  fillSensorCombo(m_sizeSensor);
  fillSensorCombo(m_angleSensor);
  fillSensorCombo(m_gradientSensor);

  m_grid.addChildInCell(new ui::Label("Size:"), 1, 1, ui::LEFT | ui::MIDDLE);
  m_grid.addChildInCell(&m_sizeSensor, 1, 1, ui::HORIZONTAL | ui::MIDDLE);
  m_grid.addChildInCell(new ui::Label("Angle:"), 1, 1, ui::LEFT | ui::MIDDLE);
  m_grid.addChildInCell(&m_angleSensor, 1, 1, ui::HORIZONTAL | ui::MIDDLE);
  m_grid.addChildInCell(new ui::Label("Color:"), 1, 1, ui::LEFT | ui::MIDDLE);
  m_grid.addChildInCell(&m_gradientSensor, 1, 1, ui::HORIZONTAL | ui::MIDDLE);
  m_grid.addChildInCell(new ui::Label("Min Size:"), 1, 1, ui::LEFT | ui::MIDDLE);
  m_grid.addChildInCell(&m_minSize, 1, 1, ui::HORIZONTAL | ui::MIDDLE);
  m_grid.addChildInCell(new ui::Label("Max Size:"), 1, 1, ui::LEFT | ui::MIDDLE);
  m_grid.addChildInCell(&m_maxSize, 1, 1, ui::HORIZONTAL | ui::MIDDLE);
  m_grid.addChildInCell(new ui::Label("Min Angle:"), 1, 1, ui::LEFT | ui::MIDDLE);
  m_grid.addChildInCell(&m_minAngle, 1, 1, ui::HORIZONTAL | ui::MIDDLE);
  m_grid.addChildInCell(new ui::Label("Max Angle:"), 1, 1, ui::LEFT | ui::MIDDLE);
  m_grid.addChildInCell(&m_maxAngle, 1, 1, ui::HORIZONTAL | ui::MIDDLE);

  addChild(&m_grid);

  m_sizeSensor.Change.connect(base::Bind<void>(&DynamicsPopup::onChanged, this));
  m_angleSensor.Change.connect(base::Bind<void>(&DynamicsPopup::onChanged, this));
  m_gradientSensor.Change.connect(base::Bind<void>(&DynamicsPopup::onChanged, this));
  m_minSize.Change.connect(base::Bind<void>(&DynamicsPopup::onChanged, this));
  m_maxSize.Change.connect(base::Bind<void>(&DynamicsPopup::onChanged, this));
  m_minAngle.Change.connect(base::Bind<void>(&DynamicsPopup::onChanged, this));
  m_maxAngle.Change.connect(base::Bind<void>(&DynamicsPopup::onChanged, this));

  syncFromOptions();
}

void DynamicsPopup::syncFromOptions()
{
  const auto& opts = tools::activeDynamicsOptions();
  m_sizeSensor.setSelectedItemIndex(sensorToIndex(opts.size));
  m_angleSensor.setSelectedItemIndex(sensorToIndex(opts.angle));
  m_gradientSensor.setSelectedItemIndex(sensorToIndex(opts.gradient));
  m_minSize.setValue(opts.minSize);
  m_maxSize.setValue(opts.maxSize);
  m_minAngle.setValue(opts.minAngle);
  m_maxAngle.setValue(opts.maxAngle);
}

void DynamicsPopup::onChanged()
{
  auto& opts = tools::activeDynamicsOptions();
  opts.size = indexToSensor(m_sizeSensor.getSelectedItemIndex());
  opts.angle = indexToSensor(m_angleSensor.getSelectedItemIndex());
  opts.gradient = indexToSensor(m_gradientSensor.getSelectedItemIndex());
  opts.minSize = m_minSize.getValue();
  opts.maxSize = std::max(opts.minSize, m_maxSize.getValue());
  opts.minAngle = m_minAngle.getValue();
  opts.maxAngle = m_maxAngle.getValue();
}

} // namespace app
