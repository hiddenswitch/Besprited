// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "app/cmd/set_frame_tag_repeat.h"

#include "doc/frame_tag.h"

namespace app::cmd
{
using namespace doc;

SetFrameTagRepeat::SetFrameTagRepeat(const FrameTag* tag, int repeat)
  : WithFrameTag(tag)
  , m_oldRepeat(tag->repeat())
  , m_newRepeat(repeat)
{
}

void SetFrameTagRepeat::onExecute()
{
  frameTag()->setRepeat(m_newRepeat);
  frameTag()->incrementVersion();
}

void SetFrameTagRepeat::onUndo()
{
  frameTag()->setRepeat(m_oldRepeat);
  frameTag()->incrementVersion();
}
} // namespace app::cmd
