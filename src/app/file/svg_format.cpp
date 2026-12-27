// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "app/document.h"
#include "app/file/file.h"
#include "app/file/file_format.h"
#include "base/file_handle.h"
#include "doc/image.h"
#include "doc/primitives.h"
#include "doc/sprite.h"
#include "render/render.h"

#include <cstdio>
#include <iomanip>
#include <sstream>
#include <string>

namespace app
{

class SvgFormat : public FileFormat
{
  const char* onGetName() const override { return "svg"; }
  const char* onGetExtensions() const override { return "svg"; }
  int onGetFlags() const override
  {
    return FILE_SUPPORT_SAVE | FILE_SUPPORT_RGB | FILE_SUPPORT_RGBA | FILE_SUPPORT_GRAY | FILE_SUPPORT_GRAYA |
           FILE_SUPPORT_INDEXED;
  }

  bool onLoad(FileOp* fop) override
  {
    fop->setError("SVG import is not supported; use SVG for pixel-art export.\n");
    return false;
  }

  bool onSave(FileOp* fop) override
  {
    const doc::Sprite* sprite = fop->document()->sprite();
    if (!sprite)
      return false;

    const int w = sprite->width();
    const int h = sprite->height();
    doc::ImageRef rgbaImg(doc::Image::create(doc::IMAGE_RGB, w, h));
    rgbaImg->clear(0);
    render::Render().renderSprite(rgbaImg.get(), sprite, 0);

    std::ostringstream ss;
    ss << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
       << "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"" << w << "\" height=\"" << h
       << "\" viewBox=\"0 0 " << w << " " << h << "\" shape-rendering=\"crispEdges\">\n";

    char hexBuf[16];
    for (int y = 0; y < h; ++y)
    {
      int x = 0;
      while (x < w)
      {
        const doc::color_t c = doc::get_pixel(rgbaImg.get(), x, y);
        const uint8_t a = doc::rgba_geta(c);
        if (a == 0)
        {
          ++x;
          continue;
        }
        int runEnd = x + 1;
        while (runEnd < w && doc::get_pixel(rgbaImg.get(), runEnd, y) == c)
          ++runEnd;
        const int runW = runEnd - x;
        std::snprintf(hexBuf, sizeof(hexBuf), "#%02x%02x%02x", doc::rgba_getr(c), doc::rgba_getg(c),
                      doc::rgba_getb(c));
        ss << "  <rect x=\"" << x << "\" y=\"" << y << "\" width=\"" << runW << "\" height=\"1\" fill=\"" << hexBuf
           << "\"";
        if (a < 255)
        {
          ss << " fill-opacity=\"" << std::fixed << std::setprecision(4) << (double(a) / 255.0) << "\"";
        }
        ss << " />\n";
        x = runEnd;
      }
    }
    ss << "</svg>\n";

    const std::string out = ss.str();
    base::FileHandle handle(base::open_file_with_exception(fop->filename(), "wb"));
    if (fwrite(out.data(), 1, out.size(), handle.get()) != out.size())
    {
      fop->setError("Error writing SVG file\n");
      return false;
    }
    return true;
  }
};

static FileFormat::Regular<SvgFormat> ff{"svg"};

} // namespace app
