// SHE Library
// Besprited | Copyright (C) 2026 Veritaware
//
// This file is released under the terms of the MIT license.
// Read LICENSE.txt for more information.

#include "tests.h"

#include "she/pointer_gesture_engine.h"

#include <cmath>
#include <vector>

using namespace she;

TEST(PointerGestureEngine, TwoFingerPanEmitsMultitouchWheelAndNoStrayStroke)
{
  std::vector<Event> events;
  PointerGestureEngine engine([&](const Event& ev) { events.push_back(ev); });
  engine.setDisplayScale(1);
  engine.setDevicePixelRatio(1.0);

  // Two fingers land 100px apart
  engine.onPointer(PointerAction::Down, 10, InputPointerKind::Touch, 200, 200, 1.0f, 100.0);
  engine.onPointer(PointerAction::Down, 11, InputPointerKind::Touch, 300, 200, 1.0f, 105.0);

  auto snap = engine.snapshot();
  EXPECT_EQ(snap.activePointerCount, 2);
  EXPECT_EQ(snap.activeTouchCount, 2);
  EXPECT_EQ(snap.activePointerIds.size(), 2u);
  EXPECT_EQ(snap.lastPointerKind, InputPointerKind::Touch);

  // Pan both fingers together by (+40, +30) keeping distance = 100px
  engine.onPointer(PointerAction::Move, 10, InputPointerKind::Touch, 240, 230, 1.0f, 120.0);
  engine.onPointer(PointerAction::Move, 11, InputPointerKind::Touch, 340, 230, 1.0f, 120.0);

  snap = engine.snapshot();
  EXPECT_EQ(snap.gestureKind, GestureKind::TwoFingerPan);
  EXPECT_FALSE(snap.pinchActive);

  int totalDx = 0;
  int totalDy = 0;
  int magnifyCount = 0;
  int downCount = 0;
  for (const auto& ev : events)
  {
    if (ev.type() == Event::MouseWheel)
    {
      EXPECT_EQ(ev.pointerType(), PointerType::Multitouch);
      EXPECT_TRUE(ev.preciseWheel());
      totalDx += ev.wheelDelta().x;
      totalDy += ev.wheelDelta().y;
    }
    if (ev.type() == Event::TouchMagnify)
      ++magnifyCount;
    if (ev.type() == Event::MouseDown)
      ++downCount;
  }
  EXPECT_EQ(magnifyCount, 0);
  EXPECT_EQ(downCount, 0);
  EXPECT_LT(totalDx, -20); // dragging fingers right scrolls viewport left
  EXPECT_LT(totalDy, -15); // dragging fingers down scrolls viewport up

  // Staggered release: lift finger 10, move finger 11 slightly, then lift finger 11.
  // Must NOT start a 1-finger drawing stroke!
  engine.onPointer(PointerAction::Up, 10, InputPointerKind::Touch, 240, 230, 0.0f, 140.0);
  engine.onPointer(PointerAction::Move, 11, InputPointerKind::Touch, 355, 245, 1.0f, 150.0);
  engine.onPointer(PointerAction::Up, 11, InputPointerKind::Touch, 355, 245, 0.0f, 160.0);

  for (const auto& ev : events)
    EXPECT_NE(ev.type(), Event::MouseDown);
  EXPECT_EQ(engine.snapshot().activePointerCount, 0);
  EXPECT_EQ(engine.snapshot().gestureKind, GestureKind::Idle);
}

TEST(PointerGestureEngine, TwoFingerPinchPanAndSnapEndOnRelease)
{
  std::vector<Event> events;
  PointerGestureEngine engine([&](const Event& ev) { events.push_back(ev); });
  engine.setDisplayScale(1);
  engine.setDevicePixelRatio(1.0);

  // Two fingers land centered at (250, 200), distance = 100px
  engine.onPointer(PointerAction::Down, 1, InputPointerKind::Touch, 200, 200, 1.0f, 100.0);
  engine.onPointer(PointerAction::Down, 2, InputPointerKind::Touch, 300, 200, 1.0f, 102.0);

  // Spread symmetrically to 150px while shifting midpoint to (270, 215)
  engine.onPointer(PointerAction::Move, 1, InputPointerKind::Touch, 195, 215, 1.0f, 120.0);
  engine.onPointer(PointerAction::Move, 2, InputPointerKind::Touch, 345, 215, 1.0f, 120.0);

  auto snap = engine.snapshot();
  EXPECT_EQ(snap.gestureKind, GestureKind::TwoFingerPinchPan);
  EXPECT_TRUE(snap.pinchActive);
  EXPECT_GT(snap.cumulativePinchScale, 1.2);

  // Lifting the first finger immediately emits TouchPhase::End so Editor snaps to integer zoom.
  engine.onPointer(PointerAction::Up, 1, InputPointerKind::Touch, 195, 215, 0.0f, 140.0);
  EXPECT_FALSE(engine.snapshot().pinchActive);

  bool sawBegin = false;
  bool sawUpdate = false;
  bool sawEnd = false;
  bool sawSimultaneousPan = false;
  double productScale = 1.0;
  for (const auto& ev : events)
  {
    if (ev.type() == Event::TouchMagnify)
    {
      EXPECT_EQ(ev.pointerType(), PointerType::Multitouch);
      if (ev.touchPhase() == Event::TouchPhase::Begin)
        sawBegin = true;
      else if (ev.touchPhase() == Event::TouchPhase::Update)
      {
        sawUpdate = true;
        productScale *= (1.0 + ev.magnification());
      }
      else if (ev.touchPhase() == Event::TouchPhase::End)
        sawEnd = true;
    }
    else if (ev.type() == Event::MouseWheel && ev.pointerType() == PointerType::Multitouch)
    {
      sawSimultaneousPan = true;
    }
  }
  EXPECT_TRUE(sawBegin);
  EXPECT_TRUE(sawUpdate);
  EXPECT_TRUE(sawEnd);
  EXPECT_TRUE(sawSimultaneousPan);
  EXPECT_NEAR(productScale, 1.5, 0.15);

  engine.onPointer(PointerAction::Up, 2, InputPointerKind::Touch, 345, 215, 0.0f, 150.0);
  EXPECT_EQ(engine.snapshot().activePointerCount, 0);
}

TEST(PointerGestureEngine, SmoothPromotionFromTwoFingerPanToPinch)
{
  std::vector<Event> events;
  PointerGestureEngine engine([&](const Event& ev) { events.push_back(ev); });

  engine.onPointer(PointerAction::Down, 1, InputPointerKind::Touch, 200, 200, 1.0f, 0.0);
  engine.onPointer(PointerAction::Down, 2, InputPointerKind::Touch, 300, 200, 1.0f, 0.0);

  // Start as a pure 2-finger pan
  engine.onPointer(PointerAction::Move, 1, InputPointerKind::Touch, 230, 200, 1.0f, 16.0);
  engine.onPointer(PointerAction::Move, 2, InputPointerKind::Touch, 330, 200, 1.0f, 16.0);
  EXPECT_EQ(engine.snapshot().gestureKind, GestureKind::TwoFingerPan);
  EXPECT_FALSE(engine.snapshot().pinchActive);

  // Now spread fingers apart without lifting -> promotes cleanly to PinchPan!
  engine.onPointer(PointerAction::Move, 1, InputPointerKind::Touch, 200, 200, 1.0f, 32.0);
  engine.onPointer(PointerAction::Move, 2, InputPointerKind::Touch, 360, 200, 1.0f, 32.0);
  EXPECT_EQ(engine.snapshot().gestureKind, GestureKind::TwoFingerPinchPan);
  EXPECT_TRUE(engine.snapshot().pinchActive);

  // Release snaps pinch
  engine.onPointer(PointerAction::Up, 1, InputPointerKind::Touch, 200, 200, 0.0f, 50.0);
  EXPECT_FALSE(engine.snapshot().pinchActive);
}

TEST(PointerGestureEngine, WebWheelClassificationTouchpadPanPinchAndDiscreteMouse)
{
  std::vector<Event> events;
  PointerGestureEngine engine([&](const Event& ev) { events.push_back(ev); });
  engine.setDisplayScale(1);

  // 1. Discrete mouse wheel (-100px notch)
  WebWheelInput mouseNotch;
  mouseNotch.x = 300;
  mouseNotch.y = 200;
  mouseNotch.deltaY = -100.0;
  mouseNotch.wheelDeltaY = 120.0;
  mouseNotch.hasWheelDelta = true;
  mouseNotch.timeMs = 100.0;
  EXPECT_EQ(engine.onWebWheel(mouseNotch), WheelClassification::DiscreteMouseWheel);
  ASSERT_FALSE(events.empty());
  EXPECT_EQ(events.back().type(), Event::MouseWheel);
  EXPECT_EQ(events.back().pointerType(), PointerType::Mouse);
  EXPECT_FALSE(events.back().preciseWheel());
  EXPECT_EQ(events.back().wheelDelta().y, -1);

  // 1b. Fractional-DPR (1.5x) discrete mouse notch (deltaY=-66.67, wheelDeltaY=120)
  events.clear();
  WebWheelInput hiDpiNotch;
  hiDpiNotch.x = 300;
  hiDpiNotch.y = 200;
  hiDpiNotch.deltaY = -100.0 / 1.5;
  hiDpiNotch.wheelDeltaY = 120.0;
  hiDpiNotch.hasWheelDelta = true;
  hiDpiNotch.dpr = 1.5;
  hiDpiNotch.timeMs = 300.0;
  EXPECT_EQ(engine.onWebWheel(hiDpiNotch), WheelClassification::DiscreteMouseWheel);
  ASSERT_EQ(events.size(), 1u);
  EXPECT_EQ(events.back().pointerType(), PointerType::Mouse);
  EXPECT_EQ(events.back().wheelDelta().y, -1);

  // 2. Linux 53px discrete mouse wheel clicks accumulate cleanly to -1 step
  events.clear();
  WebWheelInput linuxNotch;
  linuxNotch.x = 300;
  linuxNotch.y = 200;
  linuxNotch.deltaY = -53.0;
  linuxNotch.dpr = 1.0;
  linuxNotch.timeMs = 500.0;
  EXPECT_EQ(engine.onWebWheel(linuxNotch), WheelClassification::DiscreteMouseWheel);
  EXPECT_TRUE(events.empty());
  linuxNotch.timeMs = 520.0;
  EXPECT_EQ(engine.onWebWheel(linuxNotch), WheelClassification::DiscreteMouseWheel);
  ASSERT_EQ(events.size(), 1u);
  EXPECT_EQ(events.back().pointerType(), PointerType::Mouse);
  EXPECT_EQ(events.back().wheelDelta().y, -1);

  // 3. Explicit physical Ctrl + MouseWheel stays discrete with Ctrl modifier
  events.clear();
  WebWheelInput ctrlMouse = mouseNotch;
  ctrlMouse.ctrlKey = true;
  ctrlMouse.physicalCtrlDown = true;
  ctrlMouse.timeMs = 1000.0;
  EXPECT_EQ(engine.onWebWheel(ctrlMouse), WheelClassification::DiscreteMouseWheel);
  ASSERT_EQ(events.size(), 1u);
  EXPECT_EQ(events.back().modifiers(), kKeyCtrlModifier);
  EXPECT_EQ(events.back().pointerType(), PointerType::Mouse);

  // 4. Laptop touchpad two-finger pan (small/2D deltas) + sticky fast-flick inertia
  events.clear();
  WebWheelInput padPan;
  padPan.x = 300;
  padPan.y = 200;
  padPan.deltaX = 9.0;
  padPan.deltaY = 14.0;
  padPan.timeMs = 1500.0;
  EXPECT_EQ(engine.onWebWheel(padPan), WheelClassification::TouchpadPan);
  ASSERT_EQ(events.size(), 1u);
  EXPECT_EQ(events.back().pointerType(), PointerType::Multitouch);
  EXPECT_TRUE(events.back().preciseWheel());
  EXPECT_EQ(events.back().wheelDelta(), gfx::Point(9, 14));

  // Even a fast-flick 100px vertical sample within stream gap stays TouchpadPan!
  WebWheelInput fastFlick;
  fastFlick.x = 300;
  fastFlick.y = 200;
  fastFlick.deltaX = 0.0;
  fastFlick.deltaY = 100.0;
  fastFlick.timeMs = 1530.0;
  EXPECT_EQ(engine.onWebWheel(fastFlick), WheelClassification::TouchpadPan);

  // 5. Laptop trackpad pinch (ctrlKey=true without physicalCtrlDown) -> fractional Begin/Update -> idle End snap
  events.clear();
  WebWheelInput pinch;
  pinch.x = 300;
  pinch.y = 200;
  pinch.deltaY = -20.0;
  pinch.ctrlKey = true;
  pinch.physicalCtrlDown = false;
  pinch.timeMs = 2000.0;
  EXPECT_EQ(engine.onWebWheel(pinch), WheelClassification::TrackpadPinch);
  pinch.timeMs = 2020.0;
  EXPECT_EQ(engine.onWebWheel(pinch), WheelClassification::TrackpadPinch);
  EXPECT_TRUE(engine.isPinchActive());
  ASSERT_EQ(events.size(), 2u);
  EXPECT_EQ(events[0].type(), Event::TouchMagnify);
  EXPECT_EQ(events[0].touchPhase(), Event::TouchPhase::Begin);
  EXPECT_GT(events[0].magnification(), 0.0);
  EXPECT_EQ(events[1].touchPhase(), Event::TouchPhase::Update);

  // Too early -> no timeout flush yet
  EXPECT_FALSE(engine.flushTimedOutPinch(2100.0));
  EXPECT_TRUE(engine.isPinchActive());

  // Past idle window -> emits TouchPhase::End
  EXPECT_TRUE(engine.flushTimedOutPinch(2200.0));
  EXPECT_FALSE(engine.isPinchActive());
  ASSERT_EQ(events.size(), 3u);
  EXPECT_EQ(events[2].type(), Event::TouchMagnify);
  EXPECT_EQ(events[2].touchPhase(), Event::TouchPhase::End);
}

TEST(PointerGestureEngine, SafariExternalPinchDeduplicatesWheelAndPalmRejectionWorks)
{
  std::vector<Event> events;
  PointerGestureEngine engine([&](const Event& ev) { events.push_back(ev); });

  // Safari gesturestart/change suppresses duplicate ctrlKey wheel events
  engine.onExternalPinch(Event::TouchPhase::Begin, 200, 200, 0.0, 100.0);
  engine.onExternalPinch(Event::TouchPhase::Update, 200, 200, 0.25, 116.0);
  WebWheelInput dupPinch;
  dupPinch.x = 200;
  dupPinch.y = 200;
  dupPinch.deltaY = -15.0;
  dupPinch.ctrlKey = true;
  dupPinch.timeMs = 116.0;
  engine.onWebWheel(dupPinch);
  EXPECT_EQ(events.size(), 2u); // duplicate wheel suppressed!
  engine.onExternalPinch(Event::TouchPhase::End, 200, 200, 0.0, 150.0);
  ASSERT_EQ(events.size(), 3u);
  EXPECT_EQ(events.back().touchPhase(), Event::TouchPhase::End);

  // Stylus eraser + palm rejection
  events.clear();
  engine.onPointer(PointerAction::Down, 50, InputPointerKind::Eraser, 120, 120, 0.7f, 200.0);
  EXPECT_TRUE(engine.snapshot().penActive);
  EXPECT_TRUE(engine.snapshot().stylusSeen);
  // Stray palm touch while pen is down must be ignored
  engine.onPointer(PointerAction::Down, 51, InputPointerKind::Touch, 220, 220, 1.0f, 210.0);
  EXPECT_EQ(engine.snapshot().activeTouchCount, 0);
  engine.onPointer(PointerAction::Up, 50, InputPointerKind::Eraser, 125, 125, 0.0f, 230.0);
  EXPECT_FALSE(engine.snapshot().penActive);

  bool sawEraserDown = false;
  for (const auto& ev : events)
    if (ev.type() == Event::MouseDown && ev.pointerType() == PointerType::Eraser)
      sawEraserDown = true;
  EXPECT_TRUE(sawEraserDown);

  // Two-finger quick tap -> Ctrl+Z Undo; three-finger quick tap -> Ctrl+Y Redo
  events.clear();
  engine.onPointer(PointerAction::Down, 61, InputPointerKind::Touch, 100, 100, 1.0f, 300.0);
  engine.onPointer(PointerAction::Down, 62, InputPointerKind::Touch, 160, 100, 1.0f, 305.0);
  engine.onPointer(PointerAction::Up, 61, InputPointerKind::Touch, 100, 100, 0.0f, 350.0);
  engine.onPointer(PointerAction::Up, 62, InputPointerKind::Touch, 160, 100, 0.0f, 355.0);
  bool sawUndo = false;
  for (const auto& ev : events)
    if (ev.type() == Event::KeyDown && ev.scancode() == kKeyZ && ev.modifiers() == kKeyCtrlModifier)
      sawUndo = true;
  EXPECT_TRUE(sawUndo);

  // Focus-loss reset mid-pinch cleanly emits TouchPhase::End
  events.clear();
  engine.onExternalPinch(Event::TouchPhase::Begin, 150, 150, 0.0, 400.0);
  engine.onExternalPinch(Event::TouchPhase::Update, 150, 150, 0.35, 416.0);
  engine.reset(430.0);
  EXPECT_FALSE(engine.isPinchActive());
  ASSERT_FALSE(events.empty());
  EXPECT_EQ(events.back().type(), Event::TouchMagnify);
  EXPECT_EQ(events.back().touchPhase(), Event::TouchPhase::End);
}
