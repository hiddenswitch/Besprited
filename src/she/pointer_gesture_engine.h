// SHE Library
// Besprited | Copyright (C) 2026 Veritaware
//
// This file is released under the terms of the MIT license.
// Read LICENSE.txt for more information.

#pragma once

#include "she/event.h"

#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <vector>

namespace she
{

enum class InputPointerKind : std::uint8_t
{
  Unknown = 0,
  Mouse = 1,
  Touch = 2,
  Pen = 3,
  Eraser = 4,
  Touchpad = 5,
};

enum class PointerAction : std::uint8_t
{
  Down = 0,
  Move = 1,
  Up = 2,
  Cancel = 3,
};

enum class GestureKind : std::uint8_t
{
  Idle = 0,
  SingleTouchPending = 1,
  TouchDrawing = 2,
  TwoFingerPan = 3,
  TwoFingerPinchPan = 4,
  TrackpadPan = 5,
  TrackpadPinch = 6,
  PenStroke = 7,
  MouseWheel = 8,
};

enum class WheelClassification : std::uint8_t
{
  DiscreteMouseWheel = 0,
  TouchpadPan = 1,
  TrackpadPinch = 2,
};

struct PointerContact
{
  int id = 0;
  InputPointerKind kind = InputPointerKind::Unknown;
  double x = 0.0;
  double y = 0.0;
  double startX = 0.0;
  double startY = 0.0;
  float pressure = 0.0f;
  float contactWidth = 0.0f;
  float contactHeight = 0.0f;
  double downMs = 0.0;
  double lastMs = 0.0;
  bool isPrimary = false;
  bool movedInBatch = false;
};

struct WebWheelInput
{
  double x = 0.0;
  double y = 0.0;
  double deltaX = 0.0;
  double deltaY = 0.0;
  int deltaMode = 0; // 0=PIXEL, 1=LINE, 2=PAGE
  double wheelDeltaX = 0.0;
  double wheelDeltaY = 0.0;
  bool hasWheelDelta = false;
  bool ctrlKey = false;
  bool shiftKey = false;
  bool altKey = false;
  bool metaKey = false;
  bool physicalCtrlDown = false;
  double dpr = 1.0;
  double timeMs = 0.0;
};

struct PointerEngineSnapshot
{
  int activePointerCount = 0;
  int activeTouchCount = 0;
  bool penActive = false;
  bool pinchActive = false;
  bool stylusSeen = false;
  InputPointerKind lastPointerKind = InputPointerKind::Unknown;
  GestureKind gestureKind = GestureKind::Idle;
  WheelClassification lastWheelClassification = WheelClassification::DiscreteMouseWheel;
  double pinchFocalX = 0.0;
  double pinchFocalY = 0.0;
  double cumulativePinchScale = 1.0;
  std::vector<int> activePointerIds;
};

// Expressive, platform-agnostic pointer, multi-touch, touchpad, and pinch-zoom
// gesture recognizer shared by the Emscripten browser bridge and native SDL3.
class PointerGestureEngine
{
public:
  using EventSink = std::function<void(const Event&)>;

  static constexpr double kTapMs = 300.0;
  static constexpr double kTapPx = 12.0;
  static constexpr double kFingerDragPx = 3.0;
  static constexpr double kFingerHoldMs = 75.0;
  static constexpr double kHeldDragPx = 1.0;
  static constexpr double kDoubleTapMs = 300.0;
  static constexpr double kTrackpadStreamGapMs = 180.0;
  static constexpr double kTrackpadPinchIdleEndMs = 160.0;
  static constexpr double kTrackpadPinchSensitivity = 0.01;
  static constexpr double kPinchUpdateEpsilon = 0.004;

  explicit PointerGestureEngine(EventSink sink);

  void setDisplayScale(int scale);
  void setDevicePixelRatio(double dpr);

  // Handles touch, pen, and eraser pointer events in backing-pixel coordinates.
  void onPointer(PointerAction action, int pointerId, InputPointerKind kind, double x, double y, float pressure,
                 double timeMs, float contactWidth = 0.0f, float contactHeight = 0.0f, bool isPrimary = false);

  // Handles browser / touchpad wheel events, distinguishing discrete mouse
  // scroll wheels, two-finger touchpad panning, and trackpad pinch-to-zoom.
  WheelClassification onWebWheel(const WebWheelInput& input);

  // Handles explicit OS/browser pinch gestures (Safari gesturestart/change/end,
  // SDL3 SDL_EVENT_PINCH_BEGIN/UPDATE/END).
  void onExternalPinch(Event::TouchPhase phase, double x, double y, double magnification, double timeMs,
                       KeyModifiers modifiers = kKeyNoneModifier);

  // Notifies the engine that a plain mouse pointer event arrived (clears
  // active trackpad pinch if any and updates pointer metadata).
  void onMouseActivity(double x, double y, double timeMs);

  // Call periodically or from a JS timer to finalize an idle trackpad pinch
  // (Chrome/Firefox emit ctrlKey wheel events without a native pinchEnd).
  // Returns true if an End event was emitted.
  bool flushTimedOutPinch(double nowMs);

  // Cancels all active touches, pens, and gestures (e.g. window blur/focus loss).
  // If a pinch gesture was in progress, emits TouchPhase::End so zoom snaps cleanly.
  void reset(double nowMs);

  [[nodiscard]] bool hasActivePointers() const { return !m_touches.empty() || m_penDown; }
  [[nodiscard]] bool isPinchActive() const { return m_touchPinchEngaged || m_trackpadPinchActive || m_externalPinchActive; }
  [[nodiscard]] double trackpadPinchDeadlineMs() const
  {
    return m_trackpadPinchActive ? (m_lastTrackpadPinchMs + kTrackpadPinchIdleEndMs) : -1.0;
  }
  [[nodiscard]] PointerEngineSnapshot snapshot() const;

  static WheelClassification classifyWheelEvent(const WebWheelInput& input, bool inTouchpadPanStream);

private:
  struct TouchGesture
  {
    double t0 = 0.0;
    double x0 = 0.0;
    double y0 = 0.0;
    double lx = 0.0;
    double ly = 0.0;
    int maxFingers = 1;
    bool moved = false;
    bool drawing = false;
    bool drew = false;
    bool twoFingerConsumed = false;
    bool steady = true;
    bool panCommitted = false;
    bool pinchEngaged = false;
    std::vector<std::pair<double, double>> initialMoves;

    // Two-finger anchor and accumulators
    double cx0 = 0.0;
    double cy0 = 0.0;
    double d0 = 1.0;
    double dRef = 1.0;
    double px = 0.0;
    double py = 0.0;
    double sx = 0.0;
    double sy = 0.0;
    double lastMidX = 0.0;
    double lastMidY = 0.0;
  };

  struct Centroid
  {
    double x = 0.0;
    double y = 0.0;
    double distance = 1.0;
  };

  void emitEvent(const Event& ev);
  void postPointer(Event::Type type, double x, double y, PointerType pointer = PointerType::Mouse, float pressure = 0.0f,
                   Event::MouseButton button = Event::NoneButton, KeyModifiers modifiers = kKeyNoneModifier);
  void postKey(Event::Type type, KeyScancode scancode, KeyModifiers modifiers);
  void postKeyPress(KeyScancode scancode, KeyModifiers modifiers);
  void postPinch(Event::TouchPhase phase, double x, double y, double magnification,
                 KeyModifiers modifiers = kKeyNoneModifier);
  void emitClick(double x, double y, double nowMs);
  void startTouchDrawing();
  void stopTouchDrawing();
  void finishTouchPinch();
  void endTouchGesture(bool lifted, double nowMs);
  void finishTrackpadPinch();
  void onPenPointer(PointerAction action, InputPointerKind kind, double x, double y, float pressure, double timeMs);
  void onTouchContact(PointerAction action, int pointerId, double x, double y, float pressure, double timeMs,
                      float contactWidth, float contactHeight, bool isPrimary);
  [[nodiscard]] Centroid twoFingerCentroid() const;
  [[nodiscard]] gfx::Point toSurfacePoint(double backingX, double backingY) const;
  [[nodiscard]] KeyModifiers modifiersFromWheel(const WebWheelInput& input) const;

  EventSink m_sink;
  int m_displayScale = 1;
  double m_dpr = 1.0;
  bool m_displayHasMouse = false;

  std::map<int, PointerContact> m_touches;
  std::optional<TouchGesture> m_gesture;

  bool m_stylusSeen = false;
  bool m_penDown = false;
  InputPointerKind m_penKind = InputPointerKind::Pen;
  float m_penPressure = 0.0f;
  double m_penX = 0.0;
  double m_penY = 0.0;

  // Tap / double-tap tracking
  double m_lastTapMs = -1e9;
  double m_lastTapX = 0.0;
  double m_lastTapY = 0.0;

  // Touch & trackpad pinch tracking
  bool m_touchPinchEngaged = false;
  bool m_trackpadPinchActive = false;
  bool m_externalPinchActive = false;
  double m_lastTrackpadPinchMs = -1e9;
  double m_pinchFocalX = 0.0;
  double m_pinchFocalY = 0.0;
  double m_cumulativePinchScale = 1.0;

  // Wheel / touchpad stream tracking
  bool m_lastWheelWasTouchpadPan = false;
  double m_lastWheelMs = -1e9;
  double m_panRemX = 0.0;
  double m_panRemY = 0.0;
  double m_mouseWheelRemX = 0.0;
  double m_mouseWheelRemY = 0.0;

  // Diagnostics / introspection
  InputPointerKind m_lastPointerKind = InputPointerKind::Unknown;
  GestureKind m_gestureKind = GestureKind::Idle;
  WheelClassification m_lastWheelClassification = WheelClassification::DiscreteMouseWheel;
};

} // namespace she
