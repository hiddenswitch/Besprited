// Besprited | Copyright (C) 2026 Veritaware
//
// This program is free software; you can redistribute it and/or modify
// it under the terms of the GNU General Public License version 2 as
// published by the Free Software Foundation.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "app/app.h"
#include "app/cmd/set_cel_opacity.h"
#include "app/cmd/set_cel_zindex.h"
#include "app/cmd/set_layer_opacity.h"
#include "app/tools/gradient.h"
#include "app/color.h"
#include "app/color_utils.h"
#include "app/commands/command.h"
#include "app/commands/params.h"
#include "app/context_access.h"
#include "app/document.h"
#include "app/document_api.h"
#include "app/modules/gui.h"
#include "app/pref/preferences.h"
#include "app/tools/tool_box.h"
#include "app/transaction.h"
#include "app/util/expand_cel_canvas.h"
#include "doc/algorithm/skew_image.h"
#include "doc/cel.h"
#include "doc/image.h"
#include "doc/image_impl.h"
#include "doc/layer.h"
#include "doc/mask.h"
#include "doc/primitives.h"
#include "doc/sprite.h"

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace app
{
namespace
{
// Per-sprite saved visibility state for SoloLayer toggle
std::unordered_map<doc::ObjectId, std::map<doc::ObjectId, bool>>& soloSavedStates()
{
  static std::unordered_map<doc::ObjectId, std::map<doc::ObjectId, bool>> states;
  return states;
}

// Per-sprite saved opacity state for ToggleOtherLayersOpacity
std::unordered_map<doc::ObjectId, std::map<doc::ObjectId, int>>& otherOpacitySavedStates()
{
  static std::unordered_map<doc::ObjectId, std::map<doc::ObjectId, int>> states;
  return states;
}

void collectAllLayers(doc::LayerFolder* folder, std::vector<doc::Layer*>& out)
{
  for (auto it = folder->getLayerBegin(); it != folder->getLayerEnd(); ++it)
  {
    out.push_back(*it);
    if ((*it)->isFolder())
      collectAllLayers(static_cast<doc::LayerFolder*>(*it), out);
  }
}
} // namespace

class SoloLayerCommand : public Command
{
public:
  SoloLayerCommand()
    : Command("SoloLayer", "Solo Layer", CmdUIOnlyFlag)
  {
  }

protected:
  bool onEnabled(Context* ctx) override
  {
    return ctx->checkFlags(ContextFlags::ActiveDocumentIsReadable | ContextFlags::HasActiveLayer);
  }

  void onExecute(Context* ctx) override
  {
    ContextWriter writer(ctx);
    doc::Sprite* sprite = writer.sprite();
    doc::Layer* active = writer.layer();
    if (!sprite || !active)
      return;

    std::vector<doc::Layer*> all;
    collectAllLayers(sprite->folder(), all);

    auto& map = soloSavedStates();
    auto it = map.find(sprite->id());
    if (it != map.end())
    {
      for (doc::Layer* l : all)
      {
        auto saved = it->second.find(l->id());
        if (saved != it->second.end())
          l->setVisible(saved->second);
      }
      map.erase(it);
    }
    else
    {
      std::map<doc::ObjectId, bool> snapshot;
      for (doc::Layer* l : all)
        snapshot[l->id()] = l->isVisible();
      map[sprite->id()] = std::move(snapshot);

      for (doc::Layer* l : all)
        l->setVisible(false);

      // Keep active layer, its ancestors, and (if folder) its children visible
      for (doc::Layer* cur = active; cur && cur != sprite->folder(); cur = cur->parent())
        cur->setVisible(true);
      if (active->isFolder())
      {
        std::vector<doc::Layer*> children;
        collectAllLayers(static_cast<doc::LayerFolder*>(active), children);
        for (doc::Layer* c : children)
          c->setVisible(true);
      }
    }
    update_screen_for_document(writer.document());
  }
};

class LayerLockCommand : public Command
{
public:
  LayerLockCommand()
    : Command("LayerLock", "Lock Layer", CmdRecordableFlag)
  {
  }

protected:
  bool onEnabled(Context* ctx) override
  {
    return ctx->checkFlags(ContextFlags::ActiveDocumentIsWritable | ContextFlags::HasActiveLayer);
  }

  bool onChecked(Context* ctx) override
  {
    const ContextReader reader(ctx);
    return reader.layer() && !reader.layer()->isEditable();
  }

  void onExecute(Context* ctx) override
  {
    ContextWriter writer(ctx);
    if (doc::Layer* layer = writer.layer())
    {
      layer->setEditable(!layer->isEditable());
      update_screen_for_document(writer.document());
    }
  }
};

class OpacityCommandBase : public Command
{
public:
  using Command::Command;

protected:
  void onLoadParams(const Params& params) override
  {
    m_hasOpacity = params.has_param("opacity");
    m_opacity = m_hasOpacity ? params.get_as<int>("opacity") : 255;
    m_delta = params.has_param("opacityDelta") ? params.get_as<int>("opacityDelta") : 0;
  }

  bool onEnabled(Context* ctx) override
  {
    return ctx->checkFlags(ContextFlags::ActiveDocumentIsWritable | ContextFlags::ActiveLayerIsImage);
  }

  int computeTarget(int current) const { return std::clamp(m_hasOpacity ? m_opacity : (current + m_delta), 0, 255); }

private:
  bool m_hasOpacity = false;
  int m_opacity = 255;
  int m_delta = 0;
};

class LayerOpacityCommand : public OpacityCommandBase
{
public:
  LayerOpacityCommand()
    : OpacityCommandBase("LayerOpacity", "Layer Opacity", CmdRecordableFlag)
  {
  }

protected:
  void onExecute(Context* ctx) override
  {
    ContextWriter writer(ctx);
    auto* layer = dynamic_cast<doc::LayerImage*>(writer.layer());
    if (!layer)
      return;
    const int target = computeTarget(layer->opacity());
    if (target == layer->opacity())
      return;
    Transaction tx(writer.context(), "Layer Opacity", ModifyDocument);
    tx.execute(new cmd::SetLayerOpacity(layer, target));
    tx.commit();
    update_screen_for_document(writer.document());
  }
};

class CelOpacityCommand : public OpacityCommandBase
{
public:
  CelOpacityCommand()
    : OpacityCommandBase("CelOpacity", "Cel Opacity", CmdRecordableFlag)
  {
  }

protected:
  void onExecute(Context* ctx) override
  {
    ContextWriter writer(ctx);
    auto cel = writer.cel();
    if (!cel)
      return;
    const int target = computeTarget(cel->opacity());
    if (target == cel->opacity())
      return;
    Transaction tx(writer.context(), "Cel Opacity", ModifyDocument);
    tx.execute(new cmd::SetCelOpacity(cel, target));
    tx.commit();
    update_screen_for_document(writer.document());
  }
};

class ContiguousFillCommand : public Command
{
public:
  ContiguousFillCommand()
    : Command("ContiguousFill", "Contiguous Fill", CmdUIOnlyFlag)
  {
  }

protected:
  static ToolPreferences* paintBucketPref()
  {
    if (!App::instance() || !App::instance()->isGui() || !App::instance()->toolBox())
      return nullptr;
    if (tools::Tool* bucket = App::instance()->toolBox()->getToolById("paint_bucket"))
      return &Preferences::instance().tool(bucket);
    return nullptr;
  }

  bool onChecked(Context* ctx) override
  {
    (void)ctx;
    if (auto* pref = paintBucketPref())
      return pref->contiguous();
    return m_contiguous;
  }

  void onExecute(Context* ctx) override
  {
    (void)ctx;
    if (auto* pref = paintBucketPref())
    {
      pref->contiguous(!pref->contiguous());
      m_contiguous = pref->contiguous();
      return;
    }
    m_contiguous = !m_contiguous;
  }

private:
  bool m_contiguous = true;
};

class FillAndStrokeCommand : public Command
{
public:
  FillAndStrokeCommand()
    : Command("FillAndStroke", "Fill and Stroke", CmdRecordableFlag)
  {
  }

protected:
  void onLoadParams(const Params& params) override
  {
    m_fillColor = params.has_param("fillColor") ? app::Color::fromString(params.get("fillColor"))
                                                : app::Color::fromRgb(255, 255, 255);
    m_strokeColor = params.has_param("strokeColor") ? app::Color::fromString(params.get("strokeColor"))
                                                    : app::Color::fromRgb(0, 0, 0);
  }

  bool onEnabled(Context* ctx) override
  {
    return ctx->checkFlags(ContextFlags::ActiveDocumentIsWritable | ContextFlags::ActiveLayerIsEditable |
                           ContextFlags::ActiveLayerIsImage | ContextFlags::HasVisibleMask);
  }

  void onExecute(Context* ctx) override
  {
    ContextWriter writer(ctx);
    Document* document = writer.document();
    doc::Sprite* sprite = writer.sprite();
    doc::Layer* layer = writer.layer();
    doc::Mask* mask = document ? document->mask() : nullptr;
    if (!sprite || !layer || !layer->isImage() || !mask || !mask->bitmap())
      return;

    const gfx::Rect bounds = sprite->bounds() & mask->bounds();
    if (bounds.isEmpty())
      return;

    const doc::color_t fillCol = color_utils::color_for_layer(m_fillColor, layer);
    const doc::color_t strokeCol = color_utils::color_for_layer(m_strokeColor, layer);

    auto maskAt = [&](int x, int y) -> bool
    {
      const gfx::Rect& mb = mask->bounds();
      if (!mb.contains(x, y))
        return false;
      return doc::get_pixel(mask->bitmap(), x - mb.x, y - mb.y) != 0;
    };

    Transaction tx(writer.context(), "Fill and Stroke", ModifyDocument);
    {
      Site site = *writer.site();
      ExpandCelCanvas expand(site, layer, TiledMode::NONE, tx, ExpandCelCanvas::None);
      expand.validateDestCanvas(gfx::Region(bounds));
      doc::Image* img = expand.getDestCanvas();

      for (int y = bounds.y; y < bounds.y2(); ++y)
      {
        for (int x = bounds.x; x < bounds.x2(); ++x)
        {
          if (!maskAt(x, y))
            continue;
          const bool isBorder = !maskAt(x - 1, y) || !maskAt(x + 1, y) || !maskAt(x, y - 1) || !maskAt(x, y + 1);
          doc::put_pixel(img, x, y, isBorder ? strokeCol : fillCol);
        }
      }
      expand.commit();
    }
    tx.commit();
    update_screen_for_document(document);
  }

private:
  app::Color m_fillColor = app::Color::fromRgb(255, 255, 255);
  app::Color m_strokeColor = app::Color::fromRgb(0, 0, 0);
};

class ToggleOtherLayersOpacityCommand : public Command
{
public:
  ToggleOtherLayersOpacityCommand()
    : Command("ToggleOtherLayersOpacity", "Toggle Other Layers Opacity", CmdUIOnlyFlag)
  {
  }

protected:
  void onLoadParams(const Params& params) override
  {
    m_targetOpacity = params.has_param("opacity") ? std::clamp(params.get_as<int>("opacity"), 0, 255) : 96;
  }

  bool onEnabled(Context* ctx) override
  {
    return ctx->checkFlags(ContextFlags::ActiveDocumentIsReadable | ContextFlags::HasActiveLayer);
  }

  void onExecute(Context* ctx) override
  {
    ContextWriter writer(ctx);
    doc::Sprite* sprite = writer.sprite();
    doc::Layer* active = writer.layer();
    if (!sprite || !active)
      return;

    std::vector<doc::Layer*> all;
    collectAllLayers(sprite->folder(), all);

    auto& states = otherOpacitySavedStates();
    auto it = states.find(sprite->id());
    if (it != states.end())
    {
      for (doc::Layer* l : all)
      {
        if (auto* img = dynamic_cast<doc::LayerImage*>(l))
        {
          auto saved = it->second.find(l->id());
          if (saved != it->second.end())
            img->setOpacity(saved->second);
        }
      }
      states.erase(it);
    }
    else
    {
      std::map<doc::ObjectId, int> saved;
      for (doc::Layer* l : all)
      {
        if (auto* img = dynamic_cast<doc::LayerImage*>(l); img && img != active)
        {
          saved[img->id()] = img->opacity();
          img->setOpacity(std::min(img->opacity(), m_targetOpacity));
        }
      }
      states[sprite->id()] = std::move(saved);
    }
    update_screen_for_document(writer.document());
  }

private:
  int m_targetOpacity = 96;
};

class OpenGroupCommand : public Command
{
public:
  OpenGroupCommand()
    : Command("OpenGroup", "Open/Close Group", CmdUIOnlyFlag)
  {
  }

protected:
  bool onEnabled(Context* ctx) override
  {
    return ctx->checkFlags(ContextFlags::ActiveDocumentIsReadable | ContextFlags::HasActiveLayer);
  }

  void onExecute(Context* ctx) override
  {
    ContextWriter writer(ctx);
    doc::Layer* layer = writer.layer();
    if (!layer)
      return;
    doc::LayerFolder* folder = layer->isFolder() ? static_cast<doc::LayerFolder*>(layer) : layer->parent();
    if (folder && folder != writer.sprite()->folder())
    {
      folder->setCollapsed(!folder->isCollapsed());
      update_screen_for_document(writer.document());
    }
  }
};

class SwapCheckerboardColorsCommand : public Command
{
public:
  SwapCheckerboardColorsCommand()
    : Command("SwapCheckerboardColors", "Swap Checkerboard Colors", CmdUIOnlyFlag)
  {
  }

protected:
  void onExecute(Context* ctx) override
  {
    const ContextReader reader(ctx);
    auto& docPref = Preferences::instance().document(reader.document());
    const app::Color c1 = docPref.bg.color1();
    const app::Color c2 = docPref.bg.color2();
    docPref.bg.color1(c2);
    docPref.bg.color2(c1);
  }
};

class SetPlaybackSpeedCommand : public Command
{
public:
  SetPlaybackSpeedCommand()
    : Command("SetPlaybackSpeed", "Set Playback Speed", CmdUIOnlyFlag)
  {
  }

protected:
  void onLoadParams(const Params& params) override
  {
    m_multiplier = params.has_param("multiplier") ? params.get_as<double>("multiplier") : 1.0;
  }

  void onExecute(Context* ctx) override
  {
    (void)ctx;
    Preferences::instance().general.playbackSpeed(std::clamp(m_multiplier, 0.25, 4.0));
  }

private:
  double m_multiplier = 1.0;
};

class ToggleTimelineThumbnailsCommand : public Command
{
public:
  ToggleTimelineThumbnailsCommand()
    : Command("ToggleTimelineThumbnails", "Toggle Timeline Thumbnails", CmdUIOnlyFlag)
  {
  }

protected:
  void onExecute(Context* ctx) override
  {
    (void)ctx;
    auto& pref = Preferences::instance().general;
    pref.timelineThumbnails(!pref.timelineThumbnails());
  }
};

class SkewCommand : public Command
{
public:
  SkewCommand()
    : Command("Skew", "Skew", CmdRecordableFlag)
  {
  }

protected:
  void onLoadParams(const Params& params) override
  {
    m_skewX = params.has_param("skewX") ? params.get_as<double>("skewX") : 0.0;
    m_skewY = params.has_param("skewY") ? params.get_as<double>("skewY") : 0.0;
  }

  bool onEnabled(Context* ctx) override
  {
    return ctx->checkFlags(ContextFlags::ActiveDocumentIsWritable | ContextFlags::ActiveLayerIsEditable |
                           ContextFlags::ActiveLayerIsImage);
  }

  void onExecute(Context* ctx) override
  {
    ContextWriter writer(ctx);
    doc::Sprite* sprite = writer.sprite();
    auto cel = writer.cel();
    if (!sprite || !cel || !cel->image())
      return;

    doc::ImageRef sheared = doc::algorithm::skew_image(cel->image(), m_skewX, m_skewY);
    if (!sheared)
      return;

    // Fit centered back onto sprite-sized or cel-sized image via DocumentApi::replaceImage for full undo/redo!
    doc::ImageRef dst(doc::Image::create(cel->image()->pixelFormat(), cel->image()->width(), cel->image()->height()));
    dst->setMaskColor(cel->image()->maskColor());
    doc::clear_image(dst.get(), dst->maskColor());
    const int ox = (dst->width() - sheared->width()) / 2;
    const int oy = (dst->height() - sheared->height()) / 2;
    doc::copy_image(dst.get(), sheared.get(), ox, oy);

    Transaction tx(writer.context(), "Skew", ModifyDocument);
    DocumentApi api = writer.document()->getApi(tx);
    api.replaceImage(sprite, cel->imageRef(), dst);
    tx.commit();
    update_screen_for_document(writer.document());
  }

private:
  double m_skewX = 0.0;
  double m_skewY = 0.0;
};

// Gradient (linear/radial with ordered Bayer dithering 2x2 / 4x4 / 8x8)
class GradientCommand : public Command
{
public:
  GradientCommand()
    : Command("Gradient", "Gradient", CmdRecordableFlag)
  {
  }

protected:
  void onLoadParams(const Params& params) override
  {
    m_opts = tools::GradientOptions{};
    m_hasCoords = params.has_param("x0") && params.has_param("y0") && params.has_param("x1") && params.has_param("y1");
    if (m_hasCoords)
    {
      m_opts.start = gfx::Point(params.get_as<int>("x0"), params.get_as<int>("y0"));
      m_opts.end = gfx::Point(params.get_as<int>("x1"), params.get_as<int>("y1"));
    }
    const std::string type = params.get("type");
    if (type == "radial")
      m_opts.type = tools::GradientType::Radial;
    const std::string dither = params.get("dither");
    if (dither == "none")
      m_opts.dither = tools::DitherMatrix::None;
    else if (dither == "bayer2x2")
      m_opts.dither = tools::DitherMatrix::Bayer2x2;
    else if (dither == "bayer8x8")
      m_opts.dither = tools::DitherMatrix::Bayer8x8;
    else
      m_opts.dither = tools::DitherMatrix::Bayer4x4;
    if (params.has_param("opacity"))
      m_opts.opacity = std::clamp(params.get_as<int>("opacity"), 0, 255);
  }

  bool onEnabled(Context* context) override
  {
    return context->checkFlags(ContextFlags::ActiveDocumentIsWritable | ContextFlags::ActiveLayerIsImage |
                               ContextFlags::ActiveLayerIsEditable);
  }

  void onExecute(Context* context) override
  {
    ContextWriter writer(context);
    doc::Sprite* sprite = writer.sprite();
    auto* layer = dynamic_cast<doc::LayerImage*>(writer.layer());
    if (!sprite || !layer)
      return;
    auto cel = layer->cel(writer.frame());
    if (!cel || !cel->image())
      return;

    tools::GradientOptions opts = m_opts;
    if (!m_hasCoords)
    {
      opts.start = gfx::Point(0, 0);
      opts.end = gfx::Point(std::max(0, cel->image()->width() - 1), 0);
    }
    else
    {
      opts.start -= cel->position();
      opts.end -= cel->position();
    }

    auto& pref = Preferences::instance();
    const doc::color_t fg = color_utils::color_for_image(pref.colorBar.fgColor(), cel->image()->pixelFormat());
    const doc::color_t bg = color_utils::color_for_image(pref.colorBar.bgColor(), cel->image()->pixelFormat());

    doc::ImageRef dst(doc::Image::createCopy(cel->image()));
    const doc::Mask* mask = writer.document()->isMaskVisible() ? writer.document()->mask() : nullptr;
    tools::renderGradient(dst.get(), dst->bounds(), mask, sprite->palette(writer.frame()), fg, bg, opts);

    Transaction tx(writer.context(), "Gradient", ModifyDocument);
    DocumentApi api = writer.document()->getApi(tx);
    api.replaceImage(sprite, cel->imageRef(), dst);
    tx.commit();
    update_screen_for_document(writer.document());
  }

private:
  tools::GradientOptions m_opts;
  bool m_hasCoords = false;
};

// SetCelZIndex (undoable cel z-index adjustment)
class SetCelZIndexCommand : public Command
{
public:
  SetCelZIndexCommand()
    : Command("SetCelZIndex", "Set Cel Z-Index", CmdRecordableFlag)
  {
  }

protected:
  void onLoadParams(const Params& params) override
  {
    m_hasValue = params.has_param("value");
    m_value = m_hasValue ? params.get_as<int>("value") : 0;
    m_delta = params.has_param("delta") ? params.get_as<int>("delta") : 0;
  }

  bool onEnabled(Context* context) override { return context->checkFlags(ContextFlags::HasActiveCel); }

  void onExecute(Context* context) override
  {
    ContextWriter writer(context);
    auto cel = writer.cel();
    if (!cel)
      return;
    const int next = std::clamp(m_hasValue ? m_value : (int(cel->zIndex()) + m_delta), -32768, 32767);
    if (next == int(cel->zIndex()))
      return;
    Transaction tx(writer.context(), "Set Cel Z-Index", ModifyDocument);
    tx.execute(new cmd::SetCelZIndex(cel, static_cast<int16_t>(next)));
    tx.commit();
    update_screen_for_document(writer.document());
  }

private:
  bool m_hasValue = false;
  int m_value = 0;
  int m_delta = 0;
};

// ToggleLayerReference (undoable reference layer toggle)
class ToggleLayerReferenceCommand : public Command
{
public:
  ToggleLayerReferenceCommand()
    : Command("ToggleLayerReference", "Toggle Reference Layer", CmdRecordableFlag)
  {
  }

protected:
  bool onEnabled(Context* context) override
  {
    return context->checkFlags(ContextFlags::ActiveDocumentIsWritable | ContextFlags::ActiveLayerIsImage);
  }

  void onExecute(Context* context) override
  {
    ContextWriter writer(context);
    doc::Layer* layer = writer.layer();
    if (!layer || layer->isBackground())
      return;
    Transaction tx(writer.context(), "Toggle Reference Layer", ModifyDocument);
    tx.execute(new cmd::SetLayerReference(layer, !layer->isReference()));
    tx.commit();
    update_screen_for_document(writer.document());
  }
};

// ShowSlices (toggle on-canvas slice overlay visibility)
class ShowSlicesCommand : public Command
{
public:
  ShowSlicesCommand()
    : Command("ShowSlices", "Show Slices", CmdUIOnlyFlag)
  {
  }

protected:
  bool onChecked(Context* context) override
  {
    auto& docPref = Preferences::instance().document(context->activeDocument());
    return docPref.show.slices();
  }

  void onExecute(Context* context) override
  {
    auto& docPref = Preferences::instance().document(context->activeDocument());
    docPref.show.slices(!docPref.show.slices());
    if (auto* doc = context->activeDocument())
      update_screen_for_document(doc);
  }
};

std::unique_ptr<Command> CommandFactory::createGradientCommand()
{
  return std::make_unique<GradientCommand>();
}
std::unique_ptr<Command> CommandFactory::createSetCelZIndexCommand()
{
  return std::make_unique<SetCelZIndexCommand>();
}
std::unique_ptr<Command> CommandFactory::createToggleLayerReferenceCommand()
{
  return std::make_unique<ToggleLayerReferenceCommand>();
}
std::unique_ptr<Command> CommandFactory::createShowSlicesCommand()
{
  return std::make_unique<ShowSlicesCommand>();
}
std::unique_ptr<Command> CommandFactory::createSoloLayerCommand()
{
  return std::make_unique<SoloLayerCommand>();
}
std::unique_ptr<Command> CommandFactory::createLayerLockCommand()
{
  return std::make_unique<LayerLockCommand>();
}
std::unique_ptr<Command> CommandFactory::createLayerOpacityCommand()
{
  return std::make_unique<LayerOpacityCommand>();
}
std::unique_ptr<Command> CommandFactory::createCelOpacityCommand()
{
  return std::make_unique<CelOpacityCommand>();
}
std::unique_ptr<Command> CommandFactory::createContiguousFillCommand()
{
  return std::make_unique<ContiguousFillCommand>();
}
std::unique_ptr<Command> CommandFactory::createFillAndStrokeCommand()
{
  return std::make_unique<FillAndStrokeCommand>();
}
std::unique_ptr<Command> CommandFactory::createToggleOtherLayersOpacityCommand()
{
  return std::make_unique<ToggleOtherLayersOpacityCommand>();
}
std::unique_ptr<Command> CommandFactory::createOpenGroupCommand()
{
  return std::make_unique<OpenGroupCommand>();
}
std::unique_ptr<Command> CommandFactory::createSwapCheckerboardColorsCommand()
{
  return std::make_unique<SwapCheckerboardColorsCommand>();
}
std::unique_ptr<Command> CommandFactory::createSetPlaybackSpeedCommand()
{
  return std::make_unique<SetPlaybackSpeedCommand>();
}
std::unique_ptr<Command> CommandFactory::createToggleTimelineThumbnailsCommand()
{
  return std::make_unique<ToggleTimelineThumbnailsCommand>();
}
std::unique_ptr<Command> CommandFactory::createSkewCommand()
{
  return std::make_unique<SkewCommand>();
}

} // namespace app
