// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#pragma once

#include "app/cmd.h"
#include "app/cmd/with_frame_tag.h"

namespace app::cmd
{
using namespace doc;

class SetFrameTagRepeat : public Cmd,
                          public WithFrameTag
{
public:
  SetFrameTagRepeat(const FrameTag* tag, int repeat);

protected:
  void onExecute() override;
  void onUndo() override;
  size_t onMemSize() const override { return sizeof(*this); }

private:
  int m_oldRepeat;
  int m_newRepeat;
};
} // namespace app::cmd
