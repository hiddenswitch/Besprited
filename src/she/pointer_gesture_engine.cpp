// SHE Library
// Besprited | Copyright (C) 2026 Veritaware
//
// This file is released under the terms of the MIT license.
// Read LICENSE.txt for more information.

#include "she/pointer_gesture_engine.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace she
{

namespace
{

bool isFractionalDelta(double v)
{
  return std::abs(v - std::round(v)) > 1e-3;
}

bool isMultipleOf120(double v)
{
  const double a = std::abs(v);
  if (a < 1.0)
    return false;
  const double rem = std::fmod(a, 120.0);
  return rem < 1e-2 || std::abs(rem - 120.0) < 1e-2;
}

bool isStandardMouseNotchPx(double dy)
{
  const double a = std::abs(dy);
  // Common discrete mouse wheel pixel deltas across Windows (100/120/125),
  // Linux GTK/Wayland (53), and multi-notch multiples of 53/100/120.
  constexpr double kNotches[] = {53.0, 100.0, 120.0, 125.0};
  for (double n : kNotches)
  {
    const double ratio = a / n;
    const double nearest = std::round(ratio);
    if (nearest >= 1.0 && std::abs(a - nearest * n) <= 0.75)
      return true;
  }
  return false;
}

int drainSteps(double& rem)
{
  constexpr double kEps = 1e-3;
  int steps = 0;
  while (rem >= 1.0 - kEps)
  {
    ++steps;
    rem = std::max(0.0, rem - 1.0);
  }
  while (rem <= -1.0 + kEps)
  {
    --steps;
    rem = std::min(0.0, rem + 1.0);
  }
  return steps;
}

} // namespace

PointerGestureEngine::PointerGestureEngine(EventSink sink)
  : m_sink(std::move(sink))
{
}

void PointerGestureEngine::setDisplayScale(int scale)
{
  m_displayScale = std::max(1, scale);
}

void PointerGestureEngine::setDevicePixelRatio(double dpr)
{
  m_dpr = (std::isfinite(dpr) && dpr > 0.0) ? dpr : 1.0;
}

gfx::Point PointerGestureEngine::toSurfacePoint(double backingX, double backingY) const
{
  const double s = static_cast<double>(m_displayScale);
  return gfx::Point(static_cast<int>(std::floor(backingX / s)), static_cast<int>(std::floor(backingY / s)));
}

KeyModifiers PointerGestureEngine::modifiersFromWheel(const WebWheelInput& input) const
{
  int mods = kKeyNoneModifier;
  if (input.ctrlKey && input.physicalCtrlDown)
    mods |= kKeyCtrlModifier;
  if (input.shiftKey)
    mods |= kKeyShiftModifier;
  if (input.altKey)
    mods |= kKeyAltModifier;
  if (input.metaKey)
    mods |= kKeyCmdModifier;
  return static_cast<KeyModifiers>(mods);
}

void PointerGestureEngine::emitEvent(const Event& ev)
{
  if (m_sink)
    m_sink(ev);
}

void PointerGestureEngine::postPointer(Event::Type type, double x, double y, PointerType pointer, float pressure,
                                       Event::MouseButton button, KeyModifiers modifiers)
{
  if (type == Event::MouseLeave)
    m_displayHasMouse = false;
  else if (!m_displayHasMouse)
  {
    m_displayHasMouse = true;
    postPointer(Event::MouseEnter, x, y, pointer);
  }

  Event ev;
  ev.setType(type);
  ev.setPosition(toSurfacePoint(x, y));
  ev.setModifiers(modifiers);
  ev.setPointerType(pointer);
  ev.setPressure(pressure);
  ev.setButton(button);
  emitEvent(ev);
}

void PointerGestureEngine::postKey(Event::Type type, KeyScancode scancode, KeyModifiers modifiers)
{
  Event ev;
  ev.setType(type);
  ev.setScancode(scancode);
  ev.setModifiers(modifiers);
  ev.setUnicodeChar(0);
  emitEvent(ev);
}

void PointerGestureEngine::postKeyPress(KeyScancode scancode, KeyModifiers modifiers)
{
  postKey(Event::KeyDown, scancode, modifiers);
  postKey(Event::KeyUp, scancode, modifiers);
}

void PointerGestureEngine::postPinch(Event::TouchPhase phase, double x, double y, double magnification,
                                     KeyModifiers modifiers)
{
  m_pinchFocalX = x;
  m_pinchFocalY = y;
  if (phase == Event::TouchPhase::Begin)
    m_cumulativePinchScale = 1.0;
  else if (phase == Event::TouchPhase::Update)
    m_cumulativePinchScale *= std::max(0.01, 1.0 + magnification);

  Event ev;
  ev.setType(Event::TouchMagnify);
  ev.setPosition(toSurfacePoint(x, y));
  ev.setModifiers(modifiers);
  ev.setPointerType(PointerType::Multitouch);
  ev.setMagnification(magnification);
  ev.setTouchPhase(phase);
  emitEvent(ev);
}

void PointerGestureEngine::emitClick(double x, double y, double nowMs)
{
  const double tapDist = 2.0 * kTapPx * m_dpr;
  const bool twice = (nowMs - m_lastTapMs < kDoubleTapMs) && (std::hypot(x - m_lastTapX, y - m_lastTapY) < tapDist);
  postPointer(Event::MouseMove, x, y);
  postPointer(twice ? Event::MouseDoubleClick : Event::MouseDown, x, y, PointerType::Mouse, 1.0f, Event::LeftButton);
  postPointer(Event::MouseUp, x, y, PointerType::Mouse, 0.0f, Event::LeftButton);
  if (twice)
  {
    m_lastTapMs = -1e9;
  }
  else
  {
    m_lastTapMs = nowMs;
    m_lastTapX = x;
    m_lastTapY = y;
  }
}

void PointerGestureEngine::startTouchDrawing()
{
  if (!m_gesture)
    return;
  m_lastTapMs = -1e9;
  m_gesture->drawing = true;
  m_gesture->drew = true;
  m_gestureKind = GestureKind::TouchDrawing;
  postPointer(Event::MouseMove, m_gesture->x0, m_gesture->y0);
  postPointer(Event::MouseDown, m_gesture->x0, m_gesture->y0, PointerType::Mouse, 1.0f, Event::LeftButton);
  for (const auto& pt : m_gesture->initialMoves)
    postPointer(Event::MouseMove, pt.first, pt.second, PointerType::Mouse, 1.0f);
  m_gesture->initialMoves.clear();
}

void PointerGestureEngine::stopTouchDrawing()
{
  if (!m_gesture || !m_gesture->drawing)
    return;
  m_gesture->drawing = false;
  postPointer(Event::MouseUp, m_gesture->lx, m_gesture->ly, PointerType::Mouse, 0.0f, Event::LeftButton);
}

void PointerGestureEngine::finishTouchPinch()
{
  if (!m_touchPinchEngaged)
    return;
  m_touchPinchEngaged = false;
  if (m_gesture)
    m_gesture->pinchEngaged = false;
  postPinch(Event::TouchPhase::End, m_pinchFocalX, m_pinchFocalY, 0.0);
}

void PointerGestureEngine::finishTrackpadPinch()
{
  if (!m_trackpadPinchActive)
    return;
  m_trackpadPinchActive = false;
  postPinch(Event::TouchPhase::End, m_pinchFocalX, m_pinchFocalY, 0.0);
  if (!hasActivePointers() && !m_externalPinchActive)
    m_gestureKind = GestureKind::Idle;
}

void PointerGestureEngine::endTouchGesture(bool lifted, double nowMs)
{
  if (!m_gesture)
    return;
  stopTouchDrawing();
  finishTouchPinch();
  if (lifted && !m_gesture->moved && !m_gesture->drew)
  {
    const bool quick = (nowMs - m_gesture->t0) < kTapMs;
    if (m_gesture->maxFingers == 1 && (quick || !m_stylusSeen))
      emitClick(m_gesture->x0, m_gesture->y0, nowMs);
    else if (quick && m_gesture->maxFingers == 2)
      postKeyPress(kKeyZ, kKeyCtrlModifier);
    else if (quick && m_gesture->maxFingers == 3)
      postKeyPress(kKeyY, kKeyCtrlModifier);
  }
  m_gesture.reset();
  if (!m_penDown && !m_trackpadPinchActive && !m_externalPinchActive)
    m_gestureKind = GestureKind::Idle;
}

PointerGestureEngine::Centroid PointerGestureEngine::twoFingerCentroid() const
{
  const auto& a = m_touches.begin()->second;
  const auto& b = std::next(m_touches.begin())->second;
  return {(a.x + b.x) * 0.5, (a.y + b.y) * 0.5, std::max(1.0, std::hypot(a.x - b.x, a.y - b.y))};
}

void PointerGestureEngine::onPenPointer(PointerAction action, InputPointerKind kind, double x, double y, float pressure,
                                        double timeMs)
{
  (void)timeMs;
  m_stylusSeen = true;
  m_lastPointerKind = kind;
  const PointerType pt = (kind == InputPointerKind::Eraser) ? PointerType::Eraser : PointerType::Pen;
  m_penX = x;
  m_penY = y;

  if (action == PointerAction::Down)
  {
    finishTrackpadPinch();
    endTouchGesture(false, 0.0);
    m_touches.clear();
    m_penDown = true;
    m_penKind = kind;
    m_gestureKind = GestureKind::PenStroke;
  }

  if (m_penDown && action != PointerAction::Up && action != PointerAction::Cancel)
  {
    m_penPressure = (pressure > 0.0f) ? pressure : 1.0f;
    if (action == PointerAction::Down)
    {
      postPointer(Event::MouseMove, x, y, pt, m_penPressure);
      postPointer(Event::MouseDown, x, y, pt, m_penPressure, Event::LeftButton);
    }
    else
    {
      postPointer(Event::MouseMove, x, y, pt, m_penPressure);
    }
  }
  else if (m_penDown)
  {
    m_penDown = false;
    postPointer(Event::MouseUp, x, y, pt, m_penPressure, Event::LeftButton);
    m_penPressure = 0.0f;
    m_gestureKind = GestureKind::Idle;
  }
  else
  {
    m_penPressure = 0.0f;
    postPointer(Event::MouseMove, x, y, pt, 0.0f);
  }
}

void PointerGestureEngine::onTouchContact(PointerAction action, int pointerId, double x, double y, float pressure,
                                          double timeMs, float contactWidth, float contactHeight, bool isPrimary)
{
  m_lastPointerKind = InputPointerKind::Touch;
  const double tapPx = kTapPx * m_dpr;

  if (action == PointerAction::Down)
  {
    // Palm rejection while stylus is down
    if (m_penDown)
      return;
    finishTrackpadPinch();

    PointerContact c;
    c.id = pointerId;
    c.kind = InputPointerKind::Touch;
    c.x = c.startX = x;
    c.y = c.startY = y;
    c.pressure = pressure;
    c.contactWidth = contactWidth;
    c.contactHeight = contactHeight;
    c.downMs = c.lastMs = timeMs;
    c.isPrimary = isPrimary;
    m_touches[pointerId] = c;

    if (!m_gesture)
    {
      m_gesture.emplace();
      m_gesture->t0 = timeMs;
      m_gesture->x0 = m_gesture->lx = x;
      m_gesture->y0 = m_gesture->ly = y;
      m_gestureKind = GestureKind::SingleTouchPending;
    }
    else if (!m_gesture->twoFingerConsumed)
    {
      m_lastTapMs = -1e9;
      m_gesture->maxFingers = std::max<int>(m_gesture->maxFingers, static_cast<int>(m_touches.size()));
      stopTouchDrawing();
      if (m_touches.size() == 2)
      {
        for (auto& kv : m_touches)
          kv.second.movedInBatch = false;
        const Centroid mid = twoFingerCentroid();
        m_gesture->cx0 = m_gesture->px = m_gesture->lastMidX = mid.x;
        m_gesture->cy0 = m_gesture->py = m_gesture->lastMidY = mid.y;
        m_gesture->d0 = m_gesture->dRef = mid.distance;
        m_gesture->sx = 0.0;
        m_gesture->sy = 0.0;
        m_gesture->panCommitted = false;
        m_gesture->pinchEngaged = false;
      }
    }
    return;
  }

  auto it = m_touches.find(pointerId);
  if (it == m_touches.end())
    return;

  if (action == PointerAction::Move)
  {
    it->second.x = x;
    it->second.y = y;
    it->second.pressure = pressure;
    it->second.contactWidth = contactWidth;
    it->second.contactHeight = contactHeight;
    it->second.lastMs = timeMs;

    if (!m_gesture || m_gesture->twoFingerConsumed)
      return;

    if (m_touches.size() == 1 && m_gesture->maxFingers == 1)
    {
      m_gesture->lx = x;
      m_gesture->ly = y;
      const double distance = std::hypot(x - m_gesture->x0, y - m_gesture->y0);
      if (distance > tapPx)
        m_gesture->moved = true;
      if (m_gesture->drawing)
      {
        postPointer(Event::MouseMove, x, y, PointerType::Mouse, 1.0f);
      }
      else if (!m_stylusSeen)
      {
        if (m_gesture->initialMoves.empty() || x != m_gesture->initialMoves.back().first ||
            y != m_gesture->initialMoves.back().second)
        {
          m_gesture->initialMoves.emplace_back(x, y);
        }
        const bool held = (timeMs - m_gesture->t0) >= kFingerHoldMs;
        if (!held && distance >= kHeldDragPx * m_dpr)
          m_gesture->steady = false;
        if (distance >= (held && m_gesture->steady ? kHeldDragPx : kFingerDragPx) * m_dpr)
          startTouchDrawing();
      }
    }
    else if (m_touches.size() >= 2)
    {
      // Browsers deliver pointermove one finger at a time per vsync frame.
      // Evaluating distance after only the first finger of a paired 2-finger
      // pan moves produces a transient false pinch before the second finger's
      // paired sample arrives milliseconds later. Wait for both active fingers
      // to report in the same batch unless the same finger reports again
      // (meaning the other finger is genuinely anchored stationary on glass).
      auto firstIt = m_touches.begin();
      auto secondIt = std::next(firstIt);
      const bool alreadyMovedThisFinger = it->second.movedInBatch;
      it->second.movedInBatch = true;
      const bool bothMoved = firstIt->second.movedInBatch && secondIt->second.movedInBatch;
      const auto& otherContact = (it == firstIt) ? secondIt->second : firstIt->second;
      const bool otherStationary = alreadyMovedThisFinger || ((timeMs - otherContact.lastMs) > 35.0);
      if (!bothMoved && !otherStationary)
        return;

      firstIt->second.movedInBatch = false;
      secondIt->second.movedInBatch = false;

      const Centroid mid = twoFingerCentroid();
      m_gesture->lastMidX = mid.x;
      m_gesture->lastMidY = mid.y;

      const double slide = std::hypot(mid.x - m_gesture->cx0, mid.y - m_gesture->cy0);
      const double spread = std::abs(mid.distance - m_gesture->d0);
      const double relSpread = std::abs(mid.distance / m_gesture->d0 - 1.0);

      const double panThreshold = tapPx * 0.5;
      const double pinchStartPx = tapPx * 0.65;

      if (!m_gesture->panCommitted && !m_gesture->pinchEngaged)
      {
        if (slide <= panThreshold && spread <= pinchStartPx)
          return;

        m_gesture->moved = true;
        m_gesture->panCommitted = true;
        m_gesture->px = m_gesture->cx0;
        m_gesture->py = m_gesture->cy0;
        postPointer(Event::MouseMove, mid.x, mid.y, PointerType::Multitouch);

        if (spread > pinchStartPx)
        {
          m_gesture->pinchEngaged = true;
          m_touchPinchEngaged = true;
          m_gesture->dRef = m_gesture->d0;
          m_gestureKind = GestureKind::TwoFingerPinchPan;
          postPinch(Event::TouchPhase::Begin, mid.x, mid.y, 0.0);
        }
        else
        {
          m_gestureKind = GestureKind::TwoFingerPan;
        }
      }
      else if (!m_gesture->pinchEngaged)
      {
        // Promote smoothly from two-finger pan to simultaneous pinch+pan once
        // the user deliberately spreads or pinches fingers past hysteresis.
        if (spread > tapPx && relSpread > 0.08)
        {
          m_gesture->pinchEngaged = true;
          m_touchPinchEngaged = true;
          m_gesture->dRef = mid.distance;
          m_gestureKind = GestureKind::TwoFingerPinchPan;
          postPinch(Event::TouchPhase::Begin, mid.x, mid.y, 0.0);
        }
      }

      // 1. Simultaneous two-finger pan: always follow finger midpoint smoothly.
      if (m_gesture->panCommitted)
      {
        m_gesture->sx += m_gesture->px - mid.x;
        m_gesture->sy += m_gesture->py - mid.y;
        m_gesture->px = mid.x;
        m_gesture->py = mid.y;

        const double s = static_cast<double>(m_displayScale);
        const int dx = static_cast<int>(m_gesture->sx / s);
        const int dy = static_cast<int>(m_gesture->sy / s);
        if (dx != 0 || dy != 0)
        {
          m_gesture->sx -= dx * s;
          m_gesture->sy -= dy * s;
          Event ev;
          ev.setType(Event::MouseWheel);
          ev.setPosition(toSurfacePoint(mid.x, mid.y));
          ev.setModifiers(kKeyNoneModifier);
          ev.setPointerType(PointerType::Multitouch);
          ev.setWheelDelta(gfx::Point(dx, dy));
          ev.setPreciseWheel(true);
          emitEvent(ev);
        }
      }

      // 2. Naturalistic fractional pinch-to-zoom centered on the live midpoint.
      if (m_gesture->pinchEngaged)
      {
        const double ratio = mid.distance / std::max(1.0, m_gesture->dRef);
        if (std::abs(ratio - 1.0) >= kPinchUpdateEpsilon)
        {
          postPinch(Event::TouchPhase::Update, mid.x, mid.y, ratio - 1.0);
          m_gesture->dRef = mid.distance;
        }
        else
        {
          m_pinchFocalX = mid.x;
          m_pinchFocalY = mid.y;
        }
      }
    }
    return;
  }

  // Up or Cancel
  m_touches.erase(it);
  if (!m_gesture)
    return;
  if (action == PointerAction::Cancel)
    m_gesture->moved = true;

  if (m_touches.empty())
  {
    endTouchGesture(action == PointerAction::Up, timeMs);
  }
  else if (m_touches.size() < 2 && m_gesture->maxFingers >= 2)
  {
    // Releasing down to 1 finger from a 2-finger gesture immediately ends any
    // active pinch (snapping to nearest integer zoom) and prevents the
    // remaining finger from accidentally drawing a stroke.
    finishTouchPinch();
    m_gesture->twoFingerConsumed = true;
    m_gestureKind = GestureKind::Idle;
  }
}

void PointerGestureEngine::onPointer(PointerAction action, int pointerId, InputPointerKind kind, double x, double y,
                                     float pressure, double timeMs, float contactWidth, float contactHeight,
                                     bool isPrimary)
{
  if (kind == InputPointerKind::Pen || kind == InputPointerKind::Eraser)
    onPenPointer(action, kind, x, y, pressure, timeMs);
  else
    onTouchContact(action, pointerId, x, y, pressure, timeMs, contactWidth, contactHeight, isPrimary);
}

// static
WheelClassification PointerGestureEngine::classifyWheelEvent(const WebWheelInput& input, bool inTouchpadPanStream)
{
  const double dpr = (std::isfinite(input.dpr) && input.dpr > 0.0) ? input.dpr : 1.0;

  // 1. Trackpad pinch-to-zoom (Chrome, Firefox, Edge, Safari macOS/Windows/Linux
  //    precision touchpads emit synthetic wheel events with ctrlKey=true while
  //    no physical Ctrl key is held down).
  if (input.ctrlKey && !input.physicalCtrlDown && input.deltaMode == 0)
    return WheelClassification::TrackpadPinch;

  // 2. Non-pixel delta modes (DOM_DELTA_LINE, DOM_DELTA_PAGE) always come from
  //    discrete mouse scroll wheels.
  if (input.deltaMode != 0)
    return WheelClassification::DiscreteMouseWheel;

  // 3. Explicit physical Ctrl+Wheel (e.g. user keybind WheelZoom=Ctrl) is a
  //    modifier-wheel gesture, not a touchpad pan.
  if (input.ctrlKey && input.physicalCtrlDown)
    return WheelClassification::DiscreteMouseWheel;

  // 4. Horizontal or diagonal two-finger scroll (when Shift isn't remapping Y->X).
  if (std::abs(input.deltaX) > 1e-3 && !input.shiftKey)
    return WheelClassification::TouchpadPan;

  // 5. Sticky stream continuity: once a touchpad pan stream is underway, keep
  //    fast flicks & inertia frames classified as pan even if one sample hits
  //    a round pixel value like 100 or 120.
  if (inTouchpadPanStream)
    return WheelClassification::TouchpadPan;

  // 6. Standard discrete mouse wheel notches at any DPR: on fractional DPR
  //    (e.g. 1.25x or 1.5x Windows/Linux displays), Chromium divides deltaY by
  //    DPR (yielding -66.67px for a -100px click) while keeping wheelDeltaY = +/-120
  //    and deltaY * dpr = -100px. Check this BEFORE the fractional-delta rule.
  const double scaledDy = input.deltaY * dpr;
  if ((input.hasWheelDelta && isMultipleOf120(input.wheelDeltaY)) || isStandardMouseNotchPx(scaledDy) ||
      isStandardMouseNotchPx(input.deltaY))
  {
    return WheelClassification::DiscreteMouseWheel;
  }

  // 7. Fractional CSS pixel deltas (not matching a DPR-scaled mouse notch)
  //    come from high-precision touchpads.
  if (isFractionalDelta(input.deltaX) || isFractionalDelta(input.deltaY))
    return WheelClassification::TouchpadPan;

  // 8. Small pixel deltas (< 48px, strictly below Linux 53px / Win 100-120px
  //    mouse wheel notches) come from touchpads / trackpads.
  const double absY = std::abs(input.deltaY);
  if (absY > 0.0 && absY < 48.0)
    return WheelClassification::TouchpadPan;

  // 9. Non-120-multiple legacy wheelDeltaY indicates a trackpad or Magic Mouse.
  if (input.hasWheelDelta && std::abs(input.wheelDeltaY) > 0.0 && !isMultipleOf120(input.wheelDeltaY))
    return WheelClassification::TouchpadPan;

  return WheelClassification::DiscreteMouseWheel;
}

WheelClassification PointerGestureEngine::onWebWheel(const WebWheelInput& input)
{
  if (std::isfinite(input.dpr) && input.dpr > 0.0)
    m_dpr = input.dpr;

  const bool inTouchpadStream =
      m_lastWheelWasTouchpadPan && (input.timeMs - m_lastWheelMs >= 0.0) &&
      (input.timeMs - m_lastWheelMs < kTrackpadStreamGapMs);
  const WheelClassification kind = classifyWheelEvent(input, inTouchpadStream);
  m_lastWheelClassification = kind;
  m_lastWheelMs = input.timeMs;

  if (kind == WheelClassification::TrackpadPinch)
  {
    m_lastWheelWasTouchpadPan = false;
    m_lastPointerKind = InputPointerKind::Touchpad;
    m_gestureKind = GestureKind::TrackpadPinch;

    // If Safari's native gesturestart/change/end stream is already driving this
    // pinch, suppress the duplicate ctrlKey wheel event to avoid double-zooming.
    if (m_externalPinchActive)
      return kind;

    const double clampedDy = std::clamp(input.deltaY, -80.0, 80.0);
    const double mag = std::exp(-clampedDy * kTrackpadPinchSensitivity) - 1.0;

    if (!m_trackpadPinchActive)
    {
      m_trackpadPinchActive = true;
      m_lastTrackpadPinchMs = input.timeMs;
      postPinch(Event::TouchPhase::Begin, input.x, input.y, mag);
    }
    else
    {
      m_lastTrackpadPinchMs = input.timeMs;
      if (std::abs(mag) >= 1e-4)
        postPinch(Event::TouchPhase::Update, input.x, input.y, mag);
    }
    return kind;
  }

  // Leaving pinch into pan or mouse wheel snaps any active trackpad pinch cleanly.
  finishTrackpadPinch();

  if (kind == WheelClassification::TouchpadPan)
  {
    m_lastWheelWasTouchpadPan = true;
    m_lastPointerKind = InputPointerKind::Touchpad;
    m_gestureKind = GestureKind::TrackpadPan;
    m_mouseWheelRemX = 0.0;
    m_mouseWheelRemY = 0.0;

    const double s = static_cast<double>(m_displayScale);
    const double pxX = (input.deltaX * m_dpr) / s;
    const double pxY = (input.deltaY * m_dpr) / s;
    if ((pxX > 0.0 && m_panRemX < 0.0) || (pxX < 0.0 && m_panRemX > 0.0))
      m_panRemX = 0.0;
    if ((pxY > 0.0 && m_panRemY < 0.0) || (pxY < 0.0 && m_panRemY > 0.0))
      m_panRemY = 0.0;

    m_panRemX += pxX;
    m_panRemY += pxY;
    const int dx = static_cast<int>(m_panRemX);
    const int dy = static_cast<int>(m_panRemY);
    m_panRemX -= dx;
    m_panRemY -= dy;

    if (dx != 0 || dy != 0)
    {
      Event ev;
      ev.setType(Event::MouseWheel);
      ev.setPosition(toSurfacePoint(input.x, input.y));
      ev.setModifiers(modifiersFromWheel(input));
      ev.setPointerType(PointerType::Multitouch);
      ev.setWheelDelta(gfx::Point(dx, dy));
      ev.setPreciseWheel(true);
      emitEvent(ev);
    }
    return kind;
  }

  // Discrete mouse wheel
  m_lastWheelWasTouchpadPan = false;
  m_lastPointerKind = InputPointerKind::Mouse;
  m_gestureKind = GestureKind::MouseWheel;
  m_panRemX = 0.0;
  m_panRemY = 0.0;

  double rawX = 0.0;
  double rawY = 0.0;
  if (input.deltaMode == 1) // DOM_DELTA_LINE
  {
    rawX = input.deltaX / 3.0;
    rawY = input.deltaY / 3.0;
    if (std::abs(input.deltaX) >= 1.0 && std::abs(rawX) < 1.0)
      rawX = (input.deltaX > 0.0) ? 1.0 : -1.0;
    if (std::abs(input.deltaY) >= 1.0 && std::abs(rawY) < 1.0)
      rawY = (input.deltaY > 0.0) ? 1.0 : -1.0;
  }
  else if (input.deltaMode == 2) // DOM_DELTA_PAGE
  {
    rawX = input.deltaX;
    rawY = input.deltaY;
  }
  else // DOM_DELTA_PIXEL
  {
    if (input.hasWheelDelta && std::abs(input.wheelDeltaX) > 0.0 && isMultipleOf120(input.wheelDeltaX))
      rawX = -input.wheelDeltaX / 120.0;
    else
      rawX = (input.deltaX * m_dpr) / 100.0;

    if (input.hasWheelDelta && std::abs(input.wheelDeltaY) > 0.0 && isMultipleOf120(input.wheelDeltaY))
      rawY = -input.wheelDeltaY / 120.0;
    else
      rawY = (input.deltaY * m_dpr) / 100.0;
  }

  if ((rawX > 0.0 && m_mouseWheelRemX < 0.0) || (rawX < 0.0 && m_mouseWheelRemX > 0.0))
    m_mouseWheelRemX = 0.0;
  if ((rawY > 0.0 && m_mouseWheelRemY < 0.0) || (rawY < 0.0 && m_mouseWheelRemY > 0.0))
    m_mouseWheelRemY = 0.0;

  m_mouseWheelRemX += rawX;
  m_mouseWheelRemY += rawY;
  const int stepX = drainSteps(m_mouseWheelRemX);
  const int stepY = drainSteps(m_mouseWheelRemY);

  if (stepX != 0 || stepY != 0)
  {
    Event ev;
    ev.setType(Event::MouseWheel);
    ev.setPosition(toSurfacePoint(input.x, input.y));
    ev.setModifiers(modifiersFromWheel(input));
    ev.setPointerType(PointerType::Mouse);
    ev.setWheelDelta(gfx::Point(stepX, stepY));
    ev.setPreciseWheel(false);
    emitEvent(ev);
  }
  return kind;
}

void PointerGestureEngine::onExternalPinch(Event::TouchPhase phase, double x, double y, double magnification,
                                           double timeMs, KeyModifiers modifiers)
{
  (void)timeMs;
  m_lastPointerKind = InputPointerKind::Touchpad;
  if (phase == Event::TouchPhase::Begin)
  {
    m_trackpadPinchActive = false;
    m_externalPinchActive = true;
    m_gestureKind = GestureKind::TrackpadPinch;
    postPinch(Event::TouchPhase::Begin, x, y, magnification, modifiers);
  }
  else if (phase == Event::TouchPhase::Update)
  {
    if (!m_externalPinchActive)
    {
      m_externalPinchActive = true;
      m_gestureKind = GestureKind::TrackpadPinch;
      postPinch(Event::TouchPhase::Begin, x, y, magnification, modifiers);
    }
    else
    {
      postPinch(Event::TouchPhase::Update, x, y, magnification, modifiers);
    }
  }
  else
  {
    const bool wasActive = m_externalPinchActive || m_trackpadPinchActive;
    m_externalPinchActive = false;
    m_trackpadPinchActive = false;
    if (wasActive)
      postPinch(Event::TouchPhase::End, x, y, 0.0, modifiers);
    if (!hasActivePointers())
      m_gestureKind = GestureKind::Idle;
  }
}

void PointerGestureEngine::onMouseActivity(double x, double y, double timeMs)
{
  (void)x;
  (void)y;
  (void)timeMs;
  m_lastPointerKind = InputPointerKind::Mouse;
  if (m_trackpadPinchActive)
    finishTrackpadPinch();
}

bool PointerGestureEngine::flushTimedOutPinch(double nowMs)
{
  if (!m_trackpadPinchActive)
    return false;
  if (nowMs - m_lastTrackpadPinchMs < kTrackpadPinchIdleEndMs)
    return false;
  finishTrackpadPinch();
  return true;
}

void PointerGestureEngine::reset(double nowMs)
{
  finishTrackpadPinch();
  if (m_externalPinchActive)
  {
    m_externalPinchActive = false;
    postPinch(Event::TouchPhase::End, m_pinchFocalX, m_pinchFocalY, 0.0);
  }
  if (m_penDown)
  {
    const PointerType pt = (m_penKind == InputPointerKind::Eraser) ? PointerType::Eraser : PointerType::Pen;
    m_penDown = false;
    postPointer(Event::MouseUp, m_penX, m_penY, pt, 0.0f, Event::LeftButton);
    m_penPressure = 0.0f;
  }
  endTouchGesture(false, nowMs);
  m_touches.clear();
  m_lastWheelWasTouchpadPan = false;
  m_panRemX = m_panRemY = 0.0;
  m_mouseWheelRemX = m_mouseWheelRemY = 0.0;
  m_gestureKind = GestureKind::Idle;
}

PointerEngineSnapshot PointerGestureEngine::snapshot() const
{
  PointerEngineSnapshot snap;
  snap.activeTouchCount = static_cast<int>(m_touches.size());
  snap.activePointerCount = snap.activeTouchCount + (m_penDown ? 1 : 0);
  snap.penActive = m_penDown;
  snap.pinchActive = isPinchActive();
  snap.stylusSeen = m_stylusSeen;
  snap.lastPointerKind = m_lastPointerKind;
  snap.gestureKind = m_gestureKind;
  snap.lastWheelClassification = m_lastWheelClassification;
  snap.pinchFocalX = m_pinchFocalX;
  snap.pinchFocalY = m_pinchFocalY;
  snap.cumulativePinchScale = m_cumulativePinchScale;
  for (const auto& kv : m_touches)
    snap.activePointerIds.push_back(kv.first);
  return snap;
}

} // namespace she
