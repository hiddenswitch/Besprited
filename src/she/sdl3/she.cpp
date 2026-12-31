// SHE library
// Copyright (C) 2026 Veritaware
//
// This file is released under the terms of the MIT license.
// Read LICENSE.txt for more information.

// Phase 2 of the SDL3 migration (see #73, #262) ported the event loop
// (SDL_PollEvent translation, key/mouse mapping) on top of Phase 1's
// window/renderer/surface port.
//
// Phase 3 (see #73, #263) adds pen/pressure input using SDL3's own
// SDL_EVENT_PEN_* events (broader native coverage: Windows Ink, XInput2, Wayland tablet-v2,
// Cocoa) - see the SDL_EVENT_PEN_* cases in getEventInternal() below. This
// direction (and the rest of this phase) has not been validated against
// real tablet hardware.

#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "she/she.h"

#include "base/concurrent_queue.h"
#include "base/exception.h"
#include "base/scoped_value.h"
#include "base/string.h"
#include "she/sdl3/sdl3_clipboard.h"
#include "she/sdl3/sdl3_display.h"
#include "she/sdl3/sdl3_surface.h"
#include "she/common/env_languages.h"
#include "she/common/system.h"
#include "she/logger.h"
#include "she/pointer_gesture_engine.h"

#include <SDL3/SDL.h>

#include <cmath>
#include <SDL3_image/SDL_image.h>

#include <cstdlib>
#include <iostream>
#include <atomic>
#include <cassert>
#include <chrono>
#include <deque>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <vector>

float penPressure = 0;
#ifdef __EMSCRIPTEN__
// Browser input runs on the main thread, brush previews on the UI worker.
static std::atomic<bool> touchPointer{false};
#endif

namespace ui
{
#ifdef __EMSCRIPTEN__
bool is_touch_pointer()
{
  return touchPointer.load(std::memory_order_relaxed);
}
#endif

float get_pen_pressure()
{
  return penPressure;
}
} // namespace ui

#ifdef __EMSCRIPTEN__
#include <emscripten/emscripten.h>
#include <emscripten/threading.h>
namespace she
{
// Lock-free SharedArrayBuffer watchdog telemetry readable from JS/WebWorkers even if ChromeMain
// or the C++ UI worker pthread stalls:
//   [0] mainLoopTick
//   [1] presentTick
//   [2] inputPumpTick
//   [3] uiWorkerTick
//   [4] uiWorkerInputConsumedTick
//   [5] uiWorkerFlipTick
//   [6] uiWorkerPhase (0=running, 1=parked_sleep, 2=workshop_op, 99=injected_test_stall)
//   [7] activeWorkshopOpCode (0=none, 1=capture, 2=paint, 3=layers, 4=inspect, 5=layer_props, 6=cmd)
//   [8] pressedButtonsMask (bit0=L, bit1=M, bit2=R)
//   [9] breadcrumbWriteCursor
//   [10..25] 16-slot circular breadcrumb ring ((workerTick & 0xFFFF) << 16 | code)
//   [26] injectedWorkerStallMs (test-only hook)
alignas(64) static std::atomic<uint32_t> g_bespritedWatchdogState[32]{};
} // namespace she

extern "C"
{
  void bespritedWatchdogRecordBreadcrumb(uint16_t code)
  {
    const uint32_t tick = she::g_bespritedWatchdogState[3].load(std::memory_order_relaxed) & 0xFFFFu;
    const uint32_t slot = she::g_bespritedWatchdogState[9].fetch_add(1u, std::memory_order_relaxed) & 15u;
    she::g_bespritedWatchdogState[10 + slot].store((tick << 16) | uint32_t(code), std::memory_order_relaxed);
  }

  void bespritedWatchdogBumpPresent()
  {
    she::g_bespritedWatchdogState[1].fetch_add(1u, std::memory_order_relaxed);
  }

  void bespritedWatchdogBumpWorkerFlip()
  {
    she::g_bespritedWatchdogState[5].fetch_add(1u, std::memory_order_relaxed);
  }

  void bespritedWatchdogSetWorkshopOp(uint32_t opCode)
  {
    she::g_bespritedWatchdogState[7].store(opCode, std::memory_order_relaxed);
    she::g_bespritedWatchdogState[6].store(opCode ? 2u : 0u, std::memory_order_relaxed);
  }

  void onPointerEvent(int isPen, float pressure)
  {
    touchPointer.store(false, std::memory_order_relaxed);
    if (isPen)
    {
      penPressure = pressure > 0 ? pressure : 0.0001f;
    }
    else
    {
      penPressure = 0;
    }
  }

  EMSCRIPTEN_KEEPALIVE uintptr_t getBespritedWatchdogPtr()
  {
    return reinterpret_cast<uintptr_t>(&she::g_bespritedWatchdogState[0]);
  }

  EMSCRIPTEN_KEEPALIVE void injectBespritedWorkerStallForTest(int durationMs)
  {
    if (durationMs > 0)
      she::g_bespritedWatchdogState[26].store(static_cast<uint32_t>(durationMs), std::memory_order_release);
  }
}
extern bool cfginit();
#endif

static she::System* g_instance = nullptr;
static std::unordered_map<int, she::Event::MouseButton> mouseButtonMapping = {
    {SDL_BUTTON_LEFT, she::Event::LeftButton},
    {SDL_BUTTON_MIDDLE, she::Event::MiddleButton},
    {SDL_BUTTON_RIGHT, she::Event::RightButton}};
static she::KeyScancode lastScancode;
static int lastScancodeSDL;
struct Modifier
{
  const int sheModifier;
  int ascii;
  bool isPressed = false;
  Modifier(int sheModifier)
    : sheModifier(sheModifier)
  {
  }
};

static std::unordered_map<int, Modifier*> reverseKeyCodeMapping;

static std::unordered_map<SDL_Keycode, Modifier> keyCodeMapping = {
    {SDLK_UNKNOWN, she::kKeyNil},
    {static_cast<SDL_Keycode>(13), she::kKeyEnter},
    {SDLK_PERIOD, she::kKeyStop},
    {SDLK_A, she::kKeyA},
    {SDLK_B, she::kKeyB},
    {SDLK_C, she::kKeyC},
    {SDLK_D, she::kKeyD},
    {SDLK_E, she::kKeyE},
    {SDLK_F, she::kKeyF},
    {SDLK_G, she::kKeyG},
    {SDLK_H, she::kKeyH},
    {SDLK_I, she::kKeyI},
    {SDLK_J, she::kKeyJ},
    {SDLK_K, she::kKeyK},
    {SDLK_L, she::kKeyL},
    {SDLK_M, she::kKeyM},
    {SDLK_N, she::kKeyN},
    {SDLK_O, she::kKeyO},
    {SDLK_P, she::kKeyP},
    {SDLK_Q, she::kKeyQ},
    {SDLK_R, she::kKeyR},
    {SDLK_S, she::kKeyS},
    {SDLK_T, she::kKeyT},
    {SDLK_U, she::kKeyU},
    {SDLK_V, she::kKeyV},
    {SDLK_W, she::kKeyW},
    {SDLK_X, she::kKeyX},
    {SDLK_Y, she::kKeyY},
    {SDLK_Z, she::kKeyZ},
    {SDLK_0, she::kKey0},
    {SDLK_1, she::kKey1},
    {SDLK_2, she::kKey2},
    {SDLK_3, she::kKey3},
    {SDLK_4, she::kKey4},
    {SDLK_5, she::kKey5},
    {SDLK_6, she::kKey6},
    {SDLK_7, she::kKey7},
    {SDLK_8, she::kKey8},
    {SDLK_9, she::kKey9},
    {SDLK_KP_0, she::kKey0Pad},
    {SDLK_KP_1, she::kKey1Pad},
    {SDLK_KP_2, she::kKey2Pad},
    {SDLK_KP_3, she::kKey3Pad},
    {SDLK_KP_4, she::kKey4Pad},
    {SDLK_KP_5, she::kKey5Pad},
    {SDLK_KP_6, she::kKey6Pad},
    {SDLK_KP_7, she::kKey7Pad},
    {SDLK_KP_8, she::kKey8Pad},
    {SDLK_KP_9, she::kKey9Pad},
    {SDLK_F1, she::kKeyF1},
    {SDLK_F2, she::kKeyF2},
    {SDLK_F3, she::kKeyF3},
    {SDLK_F4, she::kKeyF4},
    {SDLK_F5, she::kKeyF5},
    {SDLK_F6, she::kKeyF6},
    {SDLK_F7, she::kKeyF7},
    {SDLK_F8, she::kKeyF8},
    {SDLK_F9, she::kKeyF9},
    {SDLK_F10, she::kKeyF10},
    {SDLK_F11, she::kKeyF11},
    {SDLK_F12, she::kKeyF12},
    {SDLK_ESCAPE, she::kKeyEsc},
    {SDLK_APOSTROPHE, she::kKeyTilde},
    {SDLK_MINUS, she::kKeyMinus},
    {SDLK_EQUALS, she::kKeyEquals},
    {SDLK_BACKSPACE, she::kKeyBackspace},
    {SDLK_TAB, she::kKeyTab},
    {SDLK_LEFTBRACKET, she::kKeyOpenbrace},
    {SDLK_RIGHTBRACKET, she::kKeyClosebrace},
    {SDLK_KP_ENTER, she::kKeyEnter},
    {SDLK_COLON, she::kKeyColon},
    {SDLK_APOSTROPHE, she::kKeyQuote},
    {SDLK_BACKSLASH, she::kKeyBackslash},
    // {SDLK_BACKSLASH2, she::kKeyBackslash2},
    {SDLK_COMMA, she::kKeyComma},
    {SDLK_STOP, she::kKeyStop},
    {SDLK_SLASH, she::kKeySlash},
    {SDLK_SPACE, she::kKeySpace},
    {SDLK_INSERT, she::kKeyInsert},
    {SDLK_DELETE, she::kKeyDel},
    {SDLK_HOME, she::kKeyHome},
    {SDLK_END, she::kKeyEnd},
    {SDLK_PAGEUP, she::kKeyPageUp},
    {SDLK_PAGEDOWN, she::kKeyPageDown},
    {SDLK_LEFT, she::kKeyLeft},
    {SDLK_RIGHT, she::kKeyRight},
    {SDLK_UP, she::kKeyUp},
    {SDLK_DOWN, she::kKeyDown},
    {SDLK_KP_DIVIDE, she::kKeySlashPad},
    {SDLK_ASTERISK, she::kKeyAsterisk},
    {SDLK_KP_MINUS, she::kKeyMinusPad},
    {SDLK_KP_PLUS, she::kKeyPlusPad},
    // {SDLK_KP_DEL, she::kKeyDelPad},
    {SDLK_KP_PERIOD, she::kKeyDelPad},
    {SDLK_KP_ENTER, she::kKeyEnterPad},
    {SDLK_PRINTSCREEN, she::kKeyPrtscr},
    {SDLK_PAUSE, she::kKeyPause},
    // {SDLK_ABNTC1, she::kKeyAbntC1},
    // {SDLK_YEN, she::kKeyYen},
    // {SDLK_KANA, she::kKeyKana},
    // {SDLK_CONVERT, she::kKeyConvert},
    // {SDLK_NOCONVERT, she::kKeyNoconvert},
    {SDLK_AT, she::kKeyAt},
    // {SDLK_CIRCUMFLEX, she::kKeyCircumflex},
    // {SDLK_COLON2, she::kKeyColon2},
    // {SDLK_KANJI, she::kKeyKanji},
    {SDLK_KP_EQUALS, she::kKeyEqualsPad},
    {SDLK_GRAVE, she::kKeyBackquote},
    {SDLK_SEMICOLON, she::kKeySemicolon},
    // {SDLK_COMMAND, she::kKeyCommand},
    // {SDLK_UNKNOWN1, she::kKeyUnknown1},
    // {SDLK_UNKNOWN2, she::kKeyUnknown2},
    // {SDLK_UNKNOWN3, she::kKeyUnknown3},
    // {SDLK_UNKNOWN4, she::kKeyUnknown4},
    // {SDLK_UNKNOWN5, she::kKeyUnknown5},
    // {SDLK_UNKNOWN6, she::kKeyUnknown6},
    // {SDLK_UNKNOWN7, she::kKeyUnknown7},
    // {SDLK_UNKNOWN8, she::kKeyUnknown8},
    {SDLK_LSHIFT, she::kKeyLShift},
    {SDLK_RSHIFT, she::kKeyRShift},
    {SDLK_LCTRL, she::kKeyLControl},
    {SDLK_RCTRL, she::kKeyRControl},
    {SDLK_LALT, she::kKeyAlt},
    {SDLK_RALT, she::kKeyAltGr},
    {SDLK_LGUI, she::kKeyLWin},
    // {SDLK_RWIN, she::kKeyRWin},
    {SDLK_MENU, she::kKeyMenu},
    {SDLK_SCROLLLOCK, she::kKeyScrLock},
    {SDLK_NUMLOCKCLEAR, she::kKeyNumLock},
    {SDLK_CAPSLOCK, she::kKeyCapsLock},
};

std::unordered_map<SDL_Keycode, Modifier> modifiers = {
    {SDLK_SPACE, she::kKeySpaceModifier},

    {SDLK_LALT, she::kKeyAltModifier},     {SDLK_RALT, she::kKeyAltModifier},

    {SDLK_LCTRL, she::kKeyCtrlModifier},   {SDLK_RCTRL, she::kKeyCtrlModifier},

    {SDLK_LGUI, she::kKeyCmdModifier},     {SDLK_RGUI, she::kKeyCmdModifier},

    {SDLK_LSHIFT, she::kKeyShiftModifier}, {SDLK_RSHIFT, she::kKeyShiftModifier}};

she::KeyModifiers getSheModifiers()
{
  int mod = 0;
  for (auto& entry : modifiers)
  {
    if (entry.second.isPressed)
      mod |= entry.second.sheModifier;
  }
  return static_cast<she::KeyModifiers>(mod);
}

#ifdef __EMSCRIPTEN__
// clang-format off
EM_JS(void, sync_canvas_backing_size, (int* outW, int* outH), {
  let state = Module._backingSizeCache;
  if (!state) {
    state = Module._backingSizeCache = { w: 0, h: 0, dirty: true };
    const markDirty = () => { state.dirty = true; };
    window.addEventListener('resize', markDirty, { passive: true });
    if (typeof ResizeObserver !== 'undefined' && document.documentElement) {
      try {
        const ro = new ResizeObserver(markDirty);
        ro.observe(document.documentElement);
      } catch {}
    }
  }
  if (state.dirty || state.w <= 4 || state.h <= 4 || state.lastDpr !== (window.devicePixelRatio || 1)) {
    const canvas = Module.canvas;
    const dpr = window.devicePixelRatio || 1;
    const hostW = window.innerWidth || document.documentElement.clientWidth || 1;
    const hostH = window.innerHeight || document.documentElement.clientHeight || 1;
    const backingW = Math.max(1, Math.floor(hostW * dpr));
    const backingH = Math.max(1, Math.floor(hostH * dpr));
    const cssW = (backingW / dpr) + 'px';
    const cssH = (backingH / dpr) + 'px';
    if (canvas.style.width !== cssW) canvas.style.width = cssW;
    if (canvas.style.height !== cssH) canvas.style.height = cssH;
    state.w = backingW;
    state.h = backingH;
    state.lastDpr = dpr;
    if (backingW > 4 && backingH > 4) {
      state.dirty = false;
    }
  }
  HEAP32[outW >> 2] = state.w;
  HEAP32[outH >> 2] = state.h;
});
// clang-format on

// Sends fingers, styluses, touchpad pans/pinches, and mouse wheel events through
// the expressive C++ PointerGestureEngine, leaving plain mouse strokes to SDL,
// and manages the hidden text box an on-screen keyboard types into.
EM_JS(void, setup_touch_and_typing, (), {
  const canvas = Module.canvas;
  canvas.style.touchAction = 'none'; // the page must not scroll or zoom under the fingers

  const mouse = Module.cwrap('onPointerEvent', null, [ 'number', 'number' ]);
  const touch = Module.cwrap('onTouchPointer', null, Array(10).fill('number'));
  const webWheel = Module.cwrap('onWebWheel', 'number', Array(15).fill('number'));
  const touchPinch = Module.cwrap('onTouchPinch', null, Array(5).fill('number'));
  const flushPinch = Module.cwrap('flushTimedOutPinch', 'number', ['number']);
  const getStateJson = Module.cwrap('getPointerEngineState', 'string', []);

  Module.getPointerEngineState = () =>
  {
    try
    {
      return JSON.parse(getStateJson());
    }
    catch
    {
      return null;
    }
  };

  // Track real physical Control key state so browser-synthesized ctrlKey wheel
  // events from laptop trackpad pinches are cleanly distinguished from explicit
  // Ctrl+MouseWheel shortcuts.
  let physicalCtrlDown = false;
  window.addEventListener(
      'keydown', e => {
        if (e.key === 'Control' || e.code === 'ControlLeft' || e.code === 'ControlRight')
          physicalCtrlDown = true;
      },
      {capture : true, passive : true});
  window.addEventListener(
      'keyup', e => {
        if (e.key === 'Control' || e.code === 'ControlLeft' || e.code === 'ControlRight')
          physicalCtrlDown = false;
      },
      {capture : true, passive : true});
  window.addEventListener('blur', () => { physicalCtrlDown = false; }, {capture : false, passive : true});

  let pinchEndTimer = 0;
  const schedulePinchEndFlush = () =>
  {
    clearTimeout(pinchEndTimer);
    pinchEndTimer = setTimeout(() => {
      pinchEndTimer = 0;
      if (flushPinch(performance.now()))
        Module._pumpDirectInput();
    }, 170);
  };
  const cancelPinchEndFlush = () =>
  {
    if (pinchEndTimer)
    {
      clearTimeout(pinchEndTimer);
      pinchEndTimer = 0;
    }
  };

  const toBacking = (clientX, clientY) =>
  {
    const r = canvas.getBoundingClientRect();
    const sx = (canvas.width || 1) / (r.width || 1);
    const sy = (canvas.height || 1) / (r.height || 1);
    return {x : (clientX - r.left) * sx, y : (clientY - r.top) * sy};
  };

  const types = {pointerdown : 0, pointermove : 1, pointerup : 2, pointercancel : 3};
  const listener = event =>
  {
    // SDL receives the final position directly. Middle-only drags pan by
    // screen displacement, so replaying intermediate samples wastes scroll blits.
    const pan = event.pointerType == 'mouse' && event.buttons == 4;
    const moves = event.type == 'pointermove' && !pan ? event.getCoalescedEvents?.() : null;
    if (event.pointerType == 'mouse')
    {
      if (event.type == 'pointerdown' && pinchEndTimer)
      {
        cancelPinchEndFlush();
        if (flushPinch(1e15))
          Module._pumpDirectInput();
      }
      mouse(0, 0);
      // SDL3 handles the final pointermove on #canvas. Replay earlier coalesced
      // hardware samples into SDL3's pointer handler so freehand strokes keep every point.
      if (event.buttons && moves?.length > 1 && canvas.sdlEventHandlerPointerGeneric)
      {
        for (const sample of moves.slice(0, -1))
        {
          canvas.sdlEventHandlerPointerGeneric({
            pointerType : 'mouse',
            pointerId : event.pointerId,
            button : -1,
            buttons : event.buttons,
            type : 'pointermove',
            movementX : sample.movementX || 0,
            movementY : sample.movementY || 0,
            clientX : sample.clientX,
            clientY : sample.clientY
          });
        }
      }
      return;
    }
    event.preventDefault();
    event.stopImmediatePropagation();
    cancelPinchEndFlush();
    if (event.type == 'pointerdown' && canvas.setPointerCapture)
    {
      try
      {
        canvas.setPointerCapture(event.pointerId);
      }
      catch
      {
      }
    }
    else if ((event.type == 'pointerup' || event.type == 'pointercancel') && canvas.releasePointerCapture)
    {
      try
      {
        if (canvas.hasPointerCapture?.(event.pointerId))
          canvas.releasePointerCapture(event.pointerId);
      }
      catch
      {
      }
    }
    const r = canvas.getBoundingClientRect();
    const sx = (canvas.width || 1) / (r.width || 1);
    const sy = (canvas.height || 1) / (r.height || 1);
    const isEraser = event.pointerType == 'pen' && (event.button === 5 || (event.buttons & 32) !== 0);
    const kind = isEraser ? 4 : (event.pointerType == 'pen' ? 3 : 2);
    for (const sample of (moves?.length ? moves : [event]))
    {
      touch(types[event.type], event.pointerId, kind, (sample.clientX - r.left) * sx, (sample.clientY - r.top) * sy,
            sample.pressure || 0, sample.timeStamp, sample.width || 0, sample.height || 0, event.isPrimary ? 1 : 0);
    }
    // Touch and pen stop here, before the window's input pump. Wake the
    // worker once after queuing every coalesced point of this event.
    Module._pumpDirectInput();
  };
  for (const type in types)
    canvas.addEventListener(type, listener, {capture : true});

  // Intercept wheel events in capture phase before SDL3 so touchpad two-finger
  // panning, trackpad pinch-to-zoom (ctrlKey without physical Ctrl), and discrete
  // mouse wheel scrolling are classified accurately across all browsers and DPRs.
  canvas.addEventListener(
      'wheel', event => {
        event.preventDefault();
        event.stopImmediatePropagation();
        const pt = toBacking(event.clientX, event.clientY);
        const hasWheelDelta = typeof event.wheelDeltaY === 'number' && !Number.isNaN(event.wheelDeltaY);
        const dpr = window.devicePixelRatio || 1;
        const kind = webWheel(pt.x, pt.y, event.deltaX || 0, event.deltaY || 0, event.deltaMode || 0,
                              hasWheelDelta ? (event.wheelDeltaX || 0) : 0,
                              hasWheelDelta ? (event.wheelDeltaY || 0) : 0, hasWheelDelta ? 1 : 0,
                              event.ctrlKey ? 1 : 0, event.shiftKey ? 1 : 0, event.altKey ? 1 : 0,
                              event.metaKey ? 1 : 0, physicalCtrlDown ? 1 : 0, dpr, event.timeStamp);
        if (kind === 2)
          schedulePinchEndFlush();
        else
          cancelPinchEndFlush();
        Module._pumpDirectInput();
      },
      {capture : true, passive : false});

  // Safari macOS / iPadOS native GestureEvent pinch-to-zoom with explicit End
  // lifecycle so fractional zoom snaps crisply to integer zoom on release.
  let lastSafariScale = 1.0;
  canvas.addEventListener(
      'gesturestart', event => {
        event.preventDefault();
        event.stopImmediatePropagation();
        cancelPinchEndFlush();
        lastSafariScale = event.scale > 0 ? event.scale : 1.0;
        const pt = toBacking(event.clientX || 0, event.clientY || 0);
        touchPinch(1, pt.x, pt.y, 0.0, event.timeStamp || performance.now());
        Module._pumpDirectInput();
      },
      {capture : true, passive : false});
  canvas.addEventListener(
      'gesturechange', event => {
        event.preventDefault();
        event.stopImmediatePropagation();
        const scale = event.scale > 0 ? event.scale : lastSafariScale;
        const mag = scale / Math.max(0.01, lastSafariScale) - 1.0;
        lastSafariScale = scale;
        const pt = toBacking(event.clientX || 0, event.clientY || 0);
        touchPinch(0, pt.x, pt.y, mag, event.timeStamp || performance.now());
        Module._pumpDirectInput();
      },
      {capture : true, passive : false});
  canvas.addEventListener(
      'gestureend', event => {
        event.preventDefault();
        event.stopImmediatePropagation();
        const pt = toBacking(event.clientX || 0, event.clientY || 0);
        touchPinch(2, pt.x, pt.y, 0.0, event.timeStamp || performance.now());
        lastSafariScale = 1.0;
        Module._pumpDirectInput();
      },
      {capture : true, passive : false});

  const typing = document.createElement('input');
  typing.id = 'typing';
  const attributes = {
    autocapitalize : 'off',
    autocorrect : 'off',
    autocomplete : 'off',
    spellcheck : 'false',
    enterkeyhint : 'done',
    'aria-label' : 'Typing for Besprited'
  };
  for (const name in attributes)
    typing.setAttribute(name, attributes[name]);
  typing.style.cssText =
      'position:fixed;left:0;top:0;width:1px;height:1px;opacity:0;border:0;padding:0;margin:0;font-size:16px;pointer-events:none';
  document.body.appendChild(typing);

  const text = Module.cwrap('onTypedText', null, ['string']);
  const key = Module.cwrap('onTypedKey', null, [ 'number', 'number', 'number', 'number', 'number' ]);
  const reset = () =>
  {
    typing.value = ' ';
    typing.setSelectionRange(1, 1);
  };
  typing.addEventListener('focus', reset);
  typing.addEventListener(
      'input', event => {
        if (event.inputType && event.inputType.startsWith('delete'))
        {
          key(1, 8, 0, 0, 0);
          key(0, 8, 0, 0, 0);
        }
        else if (event.data)
          text(event.data);
        reset();
      });
  const named = [ 9, 13, 27, 35, 36, 37, 38, 39, 40, 46 ];
  for (const type of['keydown', 'keyup'])
    typing.addEventListener(
        type, event => {
          event.stopPropagation();
          const shortcut = event.ctrlKey || event.metaKey || event.altKey;
          if (!named.includes(event.keyCode) && !(shortcut && event.keyCode >= 48 && event.keyCode <= 90))
            return;
          event.preventDefault();
          key(type == 'keydown' ? 1 : 0, event.keyCode, event.ctrlKey || event.metaKey ? 1 : 0, event.shiftKey ? 1 : 0,
              event.altKey ? 1 : 0);
        });
  typing.addEventListener('keypress', event => event.stopPropagation());

  let textRect = null, putAway = 0;
  Module.setTextRect = (x, y, w, h, scale) =>
  {
    clearTimeout(putAway);
    if (w <= 0 || h <= 0)
    {
      textRect = null;
      putAway = setTimeout(() =>
                                {
                                  if (!textRect && document.activeElement == typing)
                                    typing.blur();
                                },
                           100);
      return;
    }
    const r = canvas.getBoundingClientRect();
    const cssScaleX = ((r.width || 1) * (scale || 1)) / (canvas.width || 1);
    const cssScaleY = ((r.height || 1) * (scale || 1)) / (canvas.height || 1);
    const cx = x * cssScaleX, cy = y * cssScaleY, cw = w * cssScaleX, ch = h * cssScaleY;
    textRect = {x : cx, y : cy, w : cw, h : ch};
    Object.assign(typing.style,
                  {left : (r.left + cx) + 'px', top : (r.top + cy) + 'px', width : cw + 'px', height : ch + 'px'});
  };
  for (const type of['touchstart', 'touchmove', 'touchend', 'touchcancel'])
    canvas.addEventListener(type,
                            event =>
                                    {
                                      event.preventDefault();
                                      const t = event.changedTouches[0];
                                      if (type != 'touchend' || event.touches.length || !t || !textRect)
                                        return;
                                      const r = canvas.getBoundingClientRect();
                                      const x = t.clientX - r.left, y = t.clientY - r.top;
                                      if (x >= textRect.x && y >= textRect.y && x < textRect.x + textRect.w &&
                                          y < textRect.y + textRect.h)
                                        typing.focus();
                                    },
                            {passive : false});

  const button = document.getElementById('keyboard');
  if (button)
  {
    let wasUp = false;
    button.addEventListener('pointerdown', () => { wasUp = document.activeElement == typing; });
    button.addEventListener('click', () => wasUp ? typing.blur() : typing.focus());
  }
});
static int oldWidth, oldHeight;

static void addEventListener(const std::string& name, void (*function)(void*), void* data = nullptr)
{
  // clang-format off
  EM_ASM({
    Module.canvas.addEventListener(UTF8ToString($0), (event) => {
      window.event = event;
      dynCall('vi', $1, [$2]);
    });
  }, name.c_str(), function, data);
  // clang-format on
}

static bool wrapped;
static void patchEventListeners()
{
  if (wrapped)
    return;
  // clang-format off
  wrapped = EM_ASM_INT({
    let handle = 0;
    if (typeof JSEvents !== 'undefined' && JSEvents.eventHandlers) {
      JSEvents.eventHandlers.forEach(handler => {
        if (handler.eventTypeString == 'keydown' || handler.eventTypeString == 'keyup') {
          handle = handler.callbackfunc;
          let tmp = getWasmTableEntry(handle);
          function wrapper(...args) {
            let ret = tmp(...args);
            let keyCode = HEAP32[(args[1] >> 2) + 9];
            return ret && keyCode != 86;
          }
          if (tmp.name != wrapper.name)
            wasmTableMirror[handle] = wrapper;
        }
      });
    }
    return !!handle;
  });
  // clang-format on
}
#endif

static std::deque<she::Event> keybuffer;
static bool display_has_mouse = false;

namespace
{
std::mutex g_pointerEngineMutex;

she::PointerGestureEngine& pointerGestureEngine()
{
  static she::PointerGestureEngine engine(
      [](const she::Event& ev)
      {
        if (ev.type() == she::Event::MouseLeave)
          display_has_mouse = false;
        else if (ev.type() == she::Event::MouseEnter)
          display_has_mouse = true;
        if (auto* q = she::EventQueue::instance())
          q->queueEvent(ev);
      });
  return engine;
}
} // namespace

#ifdef __EMSCRIPTEN__
namespace
{
const char* pointerKindName(she::InputPointerKind k)
{
  switch (k)
  {
  case she::InputPointerKind::Mouse:
    return "mouse";
  case she::InputPointerKind::Touch:
    return "touch";
  case she::InputPointerKind::Pen:
    return "pen";
  case she::InputPointerKind::Eraser:
    return "eraser";
  case she::InputPointerKind::Touchpad:
    return "touchpad";
  default:
    return "unknown";
  }
}

const char* gestureKindName(she::GestureKind g)
{
  switch (g)
  {
  case she::GestureKind::SingleTouchPending:
    return "single-touch-pending";
  case she::GestureKind::TouchDrawing:
    return "touch-drawing";
  case she::GestureKind::TwoFingerPan:
    return "two-finger-pan";
  case she::GestureKind::TwoFingerPinchPan:
    return "two-finger-pinch-pan";
  case she::GestureKind::TrackpadPan:
    return "trackpad-pan";
  case she::GestureKind::TrackpadPinch:
    return "trackpad-pinch";
  case she::GestureKind::PenStroke:
    return "pen-stroke";
  case she::GestureKind::MouseWheel:
    return "mouse-wheel";
  default:
    return "idle";
  }
}

const char* wheelClassName(she::WheelClassification c)
{
  switch (c)
  {
  case she::WheelClassification::TouchpadPan:
    return "touchpad-pan";
  case she::WheelClassification::TrackpadPinch:
    return "trackpad-pinch";
  default:
    return "discrete-mouse-wheel";
  }
}

unsigned pointerEvents = 0;

int displayScale()
{
  return she::unique_display ? she::unique_display->scale() : 1;
}

double backingPerCss()
{
  const double dpr = emscripten_get_device_pixel_ratio();
  return dpr > 0.0 ? dpr : 1.0;
}

void key(she::Event::Type type, she::KeyScancode scancode, she::KeyModifiers modifiers, int unicodeChar = 0)
{
  she::Event ev;
  ev.setType(type);
  ev.setScancode(scancode);
  ev.setModifiers(modifiers);
  ev.setUnicodeChar(unicodeChar);
  she::EventQueue::instance()->queueEvent(ev);
}

void press(she::KeyScancode scancode, she::KeyModifiers modifiers, int unicodeChar = 0)
{
  key(she::Event::KeyDown, scancode, modifiers, unicodeChar);
  key(she::Event::KeyUp, scancode, modifiers, unicodeChar);
}

void leaveSoon()
{
  emscripten_async_call(
      [](void* events)
      {
        std::lock_guard<std::mutex> lock(g_pointerEngineMutex);
        if (uintptr_t(events) == pointerEvents && !pointerGestureEngine().hasActivePointers())
        {
          display_has_mouse = false;
          she::Event ev;
          ev.setType(she::Event::MouseLeave);
          ev.setModifiers(she::kKeyNoneModifier);
          ev.setPointerType(she::PointerType::Mouse);
          she::EventQueue::instance()->queueEvent(ev);
        }
      },
      (void*)uintptr_t(pointerEvents), 300);
}

she::KeyScancode scancodeFromKeyCode(int keyCode)
{
  if (keyCode >= 'A' && keyCode <= 'Z')
    return she::KeyScancode(she::kKeyA + keyCode - 'A');
  if (keyCode >= '0' && keyCode <= '9')
    return she::KeyScancode(she::kKey0 + keyCode - '0');
  switch (keyCode)
  {
  case 8:
    return she::kKeyBackspace;
  case 9:
    return she::kKeyTab;
  case 13:
    return she::kKeyEnter;
  case 27:
    return she::kKeyEsc;
  case 35:
    return she::kKeyEnd;
  case 36:
    return she::kKeyHome;
  case 37:
    return she::kKeyLeft;
  case 38:
    return she::kKeyUp;
  case 39:
    return she::kKeyRight;
  case 40:
    return she::kKeyDown;
  case 46:
    return she::kKeyDel;
  }
  return she::kKeyNil;
}
} // namespace

extern "C"
{
  EMSCRIPTEN_KEEPALIVE void onTouchPointer(int type, int id, int kindInt, double x, double y, float pressure,
                                           double sampleMs, float width, float height, int isPrimary)
  {
    std::lock_guard<std::mutex> lock(g_pointerEngineMutex);
    ++pointerEvents;
    const auto kind = static_cast<she::InputPointerKind>(kindInt);
    const bool isTouch = (kind == she::InputPointerKind::Touch);
    touchPointer.store(isTouch, std::memory_order_relaxed);
    if (!isTouch)
      penPressure = (type == int(she::PointerAction::Up) || type == int(she::PointerAction::Cancel))
                        ? 0.0f
                        : (pressure > 0.0f ? pressure : 1.0f);

    auto& engine = pointerGestureEngine();
    engine.setDisplayScale(displayScale());
    engine.setDevicePixelRatio(backingPerCss());
    const double nowMs = std::isfinite(sampleMs) ? sampleMs : emscripten_get_now();
    engine.onPointer(static_cast<she::PointerAction>(type), id, kind, x, y, pressure, nowMs, width, height,
                     isPrimary != 0);
    if (!engine.hasActivePointers() &&
        (type == int(she::PointerAction::Up) || type == int(she::PointerAction::Cancel)))
    {
      leaveSoon();
    }
  }

  EMSCRIPTEN_KEEPALIVE int onWebWheel(double x, double y, double deltaX, double deltaY, int deltaMode,
                                      double wheelDeltaX, double wheelDeltaY, int hasWheelDelta, int ctrlKey,
                                      int shiftKey, int altKey, int metaKey, int physicalCtrlDown, double dpr,
                                      double sampleMs)
  {
    std::lock_guard<std::mutex> lock(g_pointerEngineMutex);
    auto& engine = pointerGestureEngine();
    engine.setDisplayScale(displayScale());
    engine.setDevicePixelRatio(dpr > 0.0 ? dpr : backingPerCss());

    she::WebWheelInput in;
    in.x = x;
    in.y = y;
    in.deltaX = deltaX;
    in.deltaY = deltaY;
    in.deltaMode = deltaMode;
    in.wheelDeltaX = wheelDeltaX;
    in.wheelDeltaY = wheelDeltaY;
    in.hasWheelDelta = (hasWheelDelta != 0);
    in.ctrlKey = (ctrlKey != 0);
    in.shiftKey = (shiftKey != 0);
    in.altKey = (altKey != 0);
    in.metaKey = (metaKey != 0);
    in.physicalCtrlDown = (physicalCtrlDown != 0);
    in.dpr = (dpr > 0.0 ? dpr : backingPerCss());
    in.timeMs = std::isfinite(sampleMs) ? sampleMs : emscripten_get_now();

    const she::WheelClassification cls = engine.onWebWheel(in);
    touchPointer.store(cls != she::WheelClassification::DiscreteMouseWheel, std::memory_order_relaxed);
    return static_cast<int>(cls);
  }

  EMSCRIPTEN_KEEPALIVE void onTouchPinch(int phaseInt, double x, double y, double magnification, double sampleMs)
  {
    std::lock_guard<std::mutex> lock(g_pointerEngineMutex);
    touchPointer.store(true, std::memory_order_relaxed);
    auto& engine = pointerGestureEngine();
    engine.setDisplayScale(displayScale());
    engine.setDevicePixelRatio(backingPerCss());
    const double nowMs = std::isfinite(sampleMs) ? sampleMs : emscripten_get_now();
    engine.onExternalPinch(static_cast<she::Event::TouchPhase>(phaseInt), x, y, magnification, nowMs);
  }

  EMSCRIPTEN_KEEPALIVE int flushTimedOutPinch(double nowMs)
  {
    std::lock_guard<std::mutex> lock(g_pointerEngineMutex);
    auto& engine = pointerGestureEngine();
    return engine.flushTimedOutPinch(std::isfinite(nowMs) ? nowMs : emscripten_get_now()) ? 1 : 0;
  }

  EMSCRIPTEN_KEEPALIVE const char* getPointerEngineState()
  {
    static thread_local std::string json;
    std::lock_guard<std::mutex> lock(g_pointerEngineMutex);
    const auto s = pointerGestureEngine().snapshot();
    json = "{\"activePointerCount\":" + std::to_string(s.activePointerCount) +
           ",\"activeTouchCount\":" + std::to_string(s.activeTouchCount) +
           ",\"penActive\":" + (s.penActive ? "true" : "false") +
           ",\"pinchActive\":" + (s.pinchActive ? "true" : "false") +
           ",\"stylusSeen\":" + (s.stylusSeen ? "true" : "false") +
           ",\"lastPointerKind\":\"" + pointerKindName(s.lastPointerKind) +
           "\",\"gestureKind\":\"" + gestureKindName(s.gestureKind) +
           "\",\"lastWheelClassification\":\"" + wheelClassName(s.lastWheelClassification) +
           "\",\"cumulativePinchScale\":" + std::to_string(s.cumulativePinchScale) +
           ",\"activePointerIds\":[";
    for (size_t i = 0; i < s.activePointerIds.size(); ++i)
    {
      if (i > 0)
        json += ",";
      json += std::to_string(s.activePointerIds[i]);
    }
    json += "]}";
    return json.c_str();
  }

  void onTypedText(const char* text)
  {
    std::string str = text;
    base::utf8_const_iterator it(str.begin()), end(str.end());
    for (; it != end; ++it)
      press(she::kKeyNil, she::kKeyNoneModifier, *it);
  }

  void onTypedKey(int down, int keyCode, int ctrl, int shift, int alt)
  {
    she::KeyScancode scancode = scancodeFromKeyCode(keyCode);
    if (scancode == she::kKeyNil)
      return;
    int modifiers =
        (ctrl ? she::kKeyCtrlModifier : 0) | (shift ? she::kKeyShiftModifier : 0) | (alt ? she::kKeyAltModifier : 0);
    if (down)
    {
      key(she::Event::KeyDown, scancode, she::KeyModifiers(modifiers));
      return;
    }
    emscripten_async_call(
        [](void* arg)
        {
          auto packed = uintptr_t(arg);
          key(she::Event::KeyUp, she::KeyScancode(packed & 0xffff), she::KeyModifiers(packed >> 16));
        },
        (void*)(uintptr_t(scancode) | uintptr_t(modifiers) << 16), 50);
  }
}
#endif

namespace she
{

#ifdef __EMSCRIPTEN__
void syncInitialCanvasBackingSize(SDL_Window* window, int& outW, int& outH)
{
  int w = 0, h = 0;
  sync_canvas_backing_size(&w, &h);
  if (w > 0 && h > 0)
  {
    oldWidth = w;
    oldHeight = h;
    SDL_SetWindowSize(window, w, h);
    outW = w;
    outH = h;
  }
}
#endif

namespace
{
// SDL reports window points; the surface is in physical pixels / UI scale.
gfx::Point toSurfacePoint(float x, float y)
{
#ifdef __EMSCRIPTEN__
  int winW = 0, winH = 0;
  SDL_GetWindowSize(unique_display->window(), &winW, &winH);
  const float kx = (winW > 0 ? float(unique_display->width()) / float(winW) : 1.0f) / unique_display->scale();
  const float ky = (winH > 0 ? float(unique_display->height()) / float(winH) : 1.0f) / unique_display->scale();
  return {static_cast<int>(std::floor(x * kx)), static_cast<int>(std::floor(y * ky))};
#else
  const float k = unique_display->pixelDensity() / unique_display->scale();
  return {static_cast<int>(std::floor(x * k)), static_cast<int>(std::floor(y * k))};
#endif
}
} // namespace

void log(const std::string&)
{
  // TODO(#73)
}

namespace sdl
{
bool isMaximized;
bool isMinimized;
extern std::unordered_map<int, SDL3Display*> windowIdToDisplay;
}

class SDL3EventQueue : public EventQueue
{
public:
  PointerType pointerType = PointerType::Mouse;
  std::chrono::steady_clock::time_point lastUpTime = std::chrono::steady_clock::now();
  uint8_t lastUpButton = 0;
  gfx::Point lastUpPos{-9999, -9999};
  gfx::Point lastKnownSurfacePos{0, 0};
  uint32_t pressedButtonsMask = 0;

  static uint32_t buttonBit(Event::MouseButton btn)
  {
    switch (btn)
    {
    case Event::LeftButton:
      return 1u;
    case Event::MiddleButton:
      return 2u;
    case Event::RightButton:
      return 4u;
    default:
      return 0u;
    }
  }

  void trackQueuedEvent(const Event& ev)
  {
    if (ev.type() == Event::MouseMove || ev.type() == Event::MouseDown || ev.type() == Event::MouseDoubleClick ||
        ev.type() == Event::MouseUp)
    {
      lastKnownSurfacePos = ev.position();
    }
    if (ev.type() == Event::MouseDown || ev.type() == Event::MouseDoubleClick)
    {
      pressedButtonsMask |= buttonBit(ev.button());
#ifdef __EMSCRIPTEN__
      g_bespritedWatchdogState[8].store(pressedButtonsMask, std::memory_order_relaxed);
#endif
    }
    else if (ev.type() == Event::MouseUp)
    {
      pressedButtonsMask &= ~buttonBit(ev.button());
#ifdef __EMSCRIPTEN__
      g_bespritedWatchdogState[8].store(pressedButtonsMask, std::memory_order_relaxed);
#endif
    }
  }

  void releaseAllInputsOnFocusLoss()
  {
#ifdef __EMSCRIPTEN__
    {
      std::lock_guard<std::mutex> lock(g_pointerEngineMutex);
      pointerGestureEngine().reset(emscripten_get_now());
    }
    bespritedWatchdogRecordBreadcrumb(0x2F0u);
#else
    {
      std::lock_guard<std::mutex> lock(g_pointerEngineMutex);
      pointerGestureEngine().reset(0.0);
    }
#endif
    for (auto& entry : modifiers)
      entry.second.isPressed = false;
    for (auto& entry : keyCodeMapping)
    {
      if (entry.second.isPressed)
      {
        entry.second.isPressed = false;
        const auto sc = static_cast<she::KeyScancode>(entry.second.sheModifier);
        if (sc != she::kKeyNil)
        {
          Event kev;
          kev.setType(Event::KeyUp);
          kev.setScancode(sc);
          kev.setModifiers(she::kKeyNoneModifier);
          m_events.push(kev);
        }
      }
    }
    const Event::MouseButton btns[3] = {Event::LeftButton, Event::MiddleButton, Event::RightButton};
    for (Event::MouseButton btn : btns)
    {
      const uint32_t bit = buttonBit(btn);
      if (pressedButtonsMask & bit)
      {
        pressedButtonsMask &= ~bit;
        Event uev;
        uev.setType(Event::MouseUp);
        uev.setPosition(lastKnownSurfacePos);
        uev.setButton(btn);
        uev.setModifiers(she::kKeyNoneModifier);
        uev.setPointerType(PointerType::Mouse);
        uev.setPressure(0.0f);
        m_events.push(uev);
      }
    }
#ifdef __EMSCRIPTEN__
    g_bespritedWatchdogState[8].store(0u, std::memory_order_relaxed);
#endif
  }

  SDL3EventQueue()
  {
#if defined(__EMSCRIPTEN__)
    setup_touch_and_typing();
#endif
    if (reverseKeyCodeMapping.empty())
    {
      for (auto& entry : keyCodeMapping)
      {
        reverseKeyCodeMapping[entry.second.sheModifier] = &entry.second;
        entry.second.ascii = entry.first;
      }
    }
  }

  void forceFlip()
  {
    for (auto& entry : sdl::windowIdToDisplay)
    {
#ifdef __EMSCRIPTEN__
      entry.second->requestRepaint();
#else
      entry.second->flip({0, 0, entry.second->width(), entry.second->height()});
      entry.second->present();
#endif
    }
  }

  void refresh()
  {
    Event event;
    while (true)
    {
      event.setType(Event::None);
      getEventInternal(event, false);
      if (event.type() == Event::None)
      {
        return;
      }
      trackQueuedEvent(event);
      m_events.push(event);
#ifdef __EMSCRIPTEN__
      g_bespritedWatchdogState[2].fetch_add(1u, std::memory_order_relaxed);
#endif
    }
  }

  void getEvent(Event& event, bool) override
  {
#ifdef __EMSCRIPTEN__
    g_bespritedWatchdogState[3].fetch_add(1u, std::memory_order_relaxed);
    const uint32_t injectedMs = g_bespritedWatchdogState[26].exchange(0u, std::memory_order_acq_rel);
    if (injectedMs > 0 && !she::instance()->isGfxThread())
    {
      g_bespritedWatchdogState[6].store(99u, std::memory_order_release);
      std::this_thread::sleep_for(std::chrono::milliseconds(injectedMs));
      g_bespritedWatchdogState[6].store(0u, std::memory_order_release);
    }
#endif
    event.setType(Event::None);
    if (m_events.try_pop(event))
    {
#ifdef __EMSCRIPTEN__
      g_bespritedWatchdogState[4].fetch_add(1u, std::memory_order_relaxed);
#endif
      return;
    }
    if (she::instance()->isGfxThread())
      getEventInternal(event, false);
  }

  void getEventInternal(Event& event, bool)
  {
    SDL_Event sdlEvent;
    while (SDL_PollEvent(&sdlEvent))
    {
      switch (sdlEvent.type)
      {
      case SDL_EVENT_DID_ENTER_FOREGROUND:
        SDL3Surface::textureGen++;
        forceFlip();
        continue;

        // SDL_SYSWMEVENT has no SDL3 equivalent (SDL_SetWindowsMessageHook /
        // SDL_SetX11EventHook replace it); tablet WM-info handling moves
        // there - see #73 (tablet/WM-info phase).

      case SDL_EVENT_WINDOW_EXPOSED:
        forceFlip();
        continue;

      case SDL_EVENT_WINDOW_MAXIMIZED:
        sdl::isMaximized = true;
        sdl::isMinimized = false;
        std::cout << "Maximized" << "\n";
        continue;

      case SDL_EVENT_WINDOW_MINIMIZED:
        sdl::isMaximized = false;
        sdl::isMinimized = true;
        std::cout << "Minimized" << "\n";
        continue;

      case SDL_EVENT_WINDOW_RESTORED:
        sdl::isMaximized = false;
        sdl::isMinimized = false;
        std::cout << "Restored" << "\n";
        continue;

      // The surface is sized in physical pixels, so a point-size resize, a
      // pixel-size change and an output scale change all re-read the same size.
      case SDL_EVENT_WINDOW_RESIZED:
      case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
      case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
      {
#ifdef __EMSCRIPTEN__
        continue;
#else
        auto it = sdl::windowIdToDisplay.find(static_cast<int>(sdlEvent.window.windowID));
        if (it == sdl::windowIdToDisplay.end())
          continue;
        auto display = it->second;
        if (!display->updatePixelSize())
          continue;
        event.setType(Event::ResizeDisplay);
        event.setDisplay(display);
        return;
#endif
      }

      case SDL_EVENT_WINDOW_MOUSE_LEAVE:
        if (display_has_mouse)
        {
          display_has_mouse = false;

          Event ev;
          ev.setType(Event::MouseLeave);
          m_events.push(ev);
        }
        continue;

      case SDL_EVENT_WINDOW_FOCUS_LOST:
        // Alt-Tabbing away or losing window focus drops pending key-up and
        // mouse-up events; release all held modifiers, keys, and mouse buttons
        // so transient drag states (MovingCelState, DrawingState, ScrollingState)
        // never stay wedged holding document locks or capture.
        releaseAllInputsOnFocusLoss();
        continue;

      // Silence 'Unknown event' console spam for common/frequent SDL3
      // window events with nothing for us to react to yet.
      case SDL_EVENT_WINDOW_SHOWN:
      case SDL_EVENT_WINDOW_HIDDEN:
      case SDL_EVENT_WINDOW_MOVED:
      case SDL_EVENT_WINDOW_MOUSE_ENTER:
      case SDL_EVENT_WINDOW_FOCUS_GAINED:
      case SDL_EVENT_WINDOW_METAL_VIEW_RESIZED:
      case SDL_EVENT_WINDOW_HIT_TEST:
      case SDL_EVENT_WINDOW_ICCPROF_CHANGED:
      case SDL_EVENT_WINDOW_DISPLAY_CHANGED:
      case SDL_EVENT_WINDOW_SAFE_AREA_CHANGED:
      case SDL_EVENT_WINDOW_OCCLUDED:
      case SDL_EVENT_WINDOW_ENTER_FULLSCREEN:
      case SDL_EVENT_WINDOW_LEAVE_FULLSCREEN:
      case SDL_EVENT_WINDOW_HDR_STATE_CHANGED:
      case SDL_EVENT_WINDOW_DESTROYED:
      case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
        // Closing the app is handled elsewhere so we can ignore it here.
        continue;

      case SDL_EVENT_MOUSE_MOTION:
        if (!display_has_mouse)
        {
          display_has_mouse = true;
          Event ev;
          ev.setType(Event::MouseEnter);
          m_events.push(ev);
        }

        // Preserve event order, especially queued motion on opposite sides of
        // a button transition. The UI coalesces hover and panning moves.
        event.setType(Event::MouseMove);
        event.setModifiers(getSheModifiers());
        event.setPosition(toSurfacePoint(sdlEvent.motion.x, sdlEvent.motion.y));

        if (sdlEvent.motion.which == SDL_PEN_MOUSEID)
        {
          pointerType = PointerType::Pen;
          if (penPressure == 0.0f)
            penPressure = 0.0001f;
        }

        event.setPressure(penPressure);
        event.setPointerType(pointerType);
        return;

      case SDL_EVENT_FINGER_DOWN:
      case SDL_EVENT_FINGER_MOTION:
      case SDL_EVENT_FINGER_UP:
      case SDL_EVENT_FINGER_CANCELED:
      {
#ifndef __EMSCRIPTEN__
        if (unique_display && SDL_GetTouchDeviceType(sdlEvent.tfinger.touchID) == SDL_TOUCH_DEVICE_DIRECT)
        {
          PointerAction action = PointerAction::Move;
          if (sdlEvent.type == SDL_EVENT_FINGER_DOWN)
            action = PointerAction::Down;
          else if (sdlEvent.type == SDL_EVENT_FINGER_UP)
            action = PointerAction::Up;
          else if (sdlEvent.type == SDL_EVENT_FINGER_CANCELED)
            action = PointerAction::Cancel;

          const double bx = double(sdlEvent.tfinger.x) * double(unique_display->width());
          const double by = double(sdlEvent.tfinger.y) * double(unique_display->height());
          const double ms = double(sdlEvent.tfinger.timestamp) / 1e6;
          std::lock_guard<std::mutex> lock(g_pointerEngineMutex);
          auto& engine = pointerGestureEngine();
          engine.setDisplayScale(unique_display->scale());
          engine.setDevicePixelRatio(unique_display->pixelDensity());
          engine.onPointer(action, static_cast<int>(sdlEvent.tfinger.fingerID), InputPointerKind::Touch, bx, by,
                           sdlEvent.tfinger.pressure, ms);
          continue;
        }
#endif
        if (sdlEvent.type == SDL_EVENT_FINGER_MOTION)
          penPressure = std::max<>(sdlEvent.tfinger.pressure, 0.0001f);
        continue;
      }

      case SDL_EVENT_PEN_AXIS:
        if (sdlEvent.paxis.axis == SDL_PEN_AXIS_PRESSURE)
          penPressure = std::max(sdlEvent.paxis.value, 0.0001f);
        continue;

      case SDL_EVENT_PEN_PROXIMITY_OUT:
        // Unlike EasyTab (which never reset this), this is what stops a
        // later plain mouse click from being misreported as pen input
        // with stale pressure once a pen has touched the tablet.
        penPressure = 0.0f;
        pointerType = PointerType::Mouse;
        continue;

      // Position/clicks for these already arrive as ordinary
      // SDL_EVENT_MOUSE_* events (SDL_HINT_PEN_MOUSE_EVENTS defaults to
      // enabled), so there's nothing left to do with the raw pen events
      // themselves beyond tracking pressure above.
      case SDL_EVENT_PEN_PROXIMITY_IN:
      case SDL_EVENT_PEN_MOTION:
        // A hovering pen sends no pressure axis events, so mark it as
        // present here; get_pen_pressure() != 0 is what hides the brush
        // preview (and flags pen input) while hovering.
        if (penPressure == 0.0f)
          penPressure = 0.0001f;
        continue;

      case SDL_EVENT_PEN_DOWN:
      case SDL_EVENT_PEN_UP:
      case SDL_EVENT_PEN_BUTTON_DOWN:
      case SDL_EVENT_PEN_BUTTON_UP:
        continue;

      case SDL_EVENT_MOUSE_WHEEL:
#ifdef __EMSCRIPTEN__
      {
        static float webRemX = 0.0f, webRemY = 0.0f;
        const float dpr = static_cast<float>(backingPerCss());
        const float rawX = -sdlEvent.wheel.x * dpr;
        const float rawY = -sdlEvent.wheel.y * dpr;
        if ((rawX > 0.0f && webRemX < 0.0f) || (rawX < 0.0f && webRemX > 0.0f))
          webRemX = 0.0f;
        if ((rawY > 0.0f && webRemY < 0.0f) || (rawY < 0.0f && webRemY > 0.0f))
          webRemY = 0.0f;
        webRemX += rawX;
        webRemY += rawY;
        auto drainSteps = [](float& rem) -> int
        {
          constexpr float eps = 1e-3f;
          int steps = 0;
          while (rem >= 1.0f - eps)
          {
            ++steps;
            rem = std::max(0.0f, rem - 1.0f);
          }
          while (rem <= -1.0f + eps)
          {
            --steps;
            rem = std::min(0.0f, rem + 1.0f);
          }
          return steps;
        };
        const int stepX = drainSteps(webRemX);
        const int stepY = drainSteps(webRemY);
        if (stepX == 0 && stepY == 0)
          continue;
        event.setType(Event::MouseWheel);
        event.setModifiers(getSheModifiers());
        {
          float x, y;
          SDL_GetMouseState(&x, &y);
          event.setPosition(toSurfacePoint(x, y));
        }
        event.setWheelDelta({stepX, stepY});
        event.setPreciseWheel(false);
        event.setPointerType(PointerType::Mouse);
        return;
      }
#else
        event.setType(Event::MouseWheel);
        event.setModifiers(getSheModifiers());
        {
          float x, y;
          SDL_GetMouseState(&x, &y);
          event.setPosition(toSurfacePoint(x, y));
        }
        // Fractional deltas come from touch-like devices (trackpads, magic
        // mice); SDL reports them scaled down by 10 relative to pixels.
        if (sdlEvent.wheel.x != float(sdlEvent.wheel.integer_x) || sdlEvent.wheel.y != float(sdlEvent.wheel.integer_y))
        {
          static float remX = 0.0f, remY = 0.0f;
          remX += -sdlEvent.wheel.x * 10.0f;
          remY += -sdlEvent.wheel.y * 10.0f;
          const int dx = int(remX), dy = int(remY);
          remX -= float(dx);
          remY -= float(dy);
          if (dx == 0 && dy == 0)
          {
            event.setType(Event::None);
            continue;
          }
          event.setWheelDelta({dx, dy});
          event.setPreciseWheel(true);
          event.setPointerType(PointerType::Multitouch);
        }
        else
        {
          event.setWheelDelta({-sdlEvent.wheel.integer_x, -sdlEvent.wheel.integer_y});
          event.setPreciseWheel(false);
          event.setPointerType(PointerType::Mouse);
        }
        return;
#endif

#if SDL_MAJOR_VERSION > 3 || (SDL_MAJOR_VERSION == 3 && SDL_MINOR_VERSION >= 4)
      case SDL_EVENT_PINCH_BEGIN:
      case SDL_EVENT_PINCH_UPDATE:
      case SDL_EVENT_PINCH_END:
      {
        event.setType(Event::TouchMagnify);
        event.setModifiers(getSheModifiers());
        event.setPointerType(PointerType::Multitouch);
        if (sdlEvent.type == SDL_EVENT_PINCH_BEGIN)
        {
          event.setTouchPhase(Event::TouchPhase::Begin);
          event.setMagnification(0.0);
        }
        else if (sdlEvent.type == SDL_EVENT_PINCH_END)
        {
          event.setTouchPhase(Event::TouchPhase::End);
          event.setMagnification(0.0);
        }
        else
        {
          event.setTouchPhase(Event::TouchPhase::Update);
          event.setMagnification(sdlEvent.pinch.scale - 1.0f);
        }
        float x, y;
        SDL_GetMouseState(&x, &y);
        event.setPosition(toSurfacePoint(x, y));
        return;
      }
#endif

      case SDL_EVENT_MOUSE_BUTTON_UP:
      case SDL_EVENT_MOUSE_BUTTON_DOWN:
      {
        auto type = sdlEvent.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? Event::MouseDown : Event::MouseUp;
        event.setType(type);
        const gfx::Point surfacePos = toSurfacePoint(sdlEvent.button.x, sdlEvent.button.y);
        event.setPosition(surfacePos);
        event.setButton(mouseButtonMapping[sdlEvent.button.button]);
        event.setModifiers(getSheModifiers());

        // The synthesized mouse event tells us it came from a pen even if
        // no pressure axis event has arrived yet (e.g. first touch after
        // the pen re-entered proximity, which reset penPressure to 0).
        if (sdlEvent.button.which == SDL_PEN_MOUSEID || penPressure > 0.0f)
        {
          pointerType = PointerType::Pen;
          event.setPressure(std::max(penPressure, 0.0001f));
        }
        else
        {
          pointerType = PointerType::Mouse;
          event.setPressure(sdlEvent.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? 1.0f : 0.0f);
        }
        event.setPointerType(pointerType);

        auto now = std::chrono::steady_clock::now();
        auto delta = now - lastUpTime;
        // A double click replaces the second press (the matching release
        // still follows). ui::Widget turns it back into a mouse down, so
        // emitting it after the release left a press with no release,
        // which kept a freehand stroke running after a quick double tap.
        // Only synthesize double-click for left-button presses near the
        // previous left-button release so right-clicks never misfire.
        if (sdlEvent.type == SDL_EVENT_MOUSE_BUTTON_DOWN)
        {
          using namespace std::chrono_literals;
          if (sdlEvent.button.button == SDL_BUTTON_LEFT &&
              lastUpButton == SDL_BUTTON_LEFT &&
              delta < 200ms &&
              std::abs(surfacePos.x - lastUpPos.x) <= 6 &&
              std::abs(surfacePos.y - lastUpPos.y) <= 6)
          {
            event.setType(Event::MouseDoubleClick);
          }
        }
        else
        {
          lastUpTime = now;
          lastUpButton = sdlEvent.button.button;
          lastUpPos = surfacePos;
        }

        return;
      }

      case SDL_EVENT_KEY_DOWN:
      case SDL_EVENT_KEY_UP:
      {
        Event event;
        const bool isPressed = sdlEvent.type == SDL_EVENT_KEY_DOWN;
        SDL_Keycode normalizedKey = sdlEvent.key.key;
        if (normalizedKey >= 'A' && normalizedKey <= 'Z')
          normalizedKey = normalizedKey - 'A' + 'a';

        auto modifierIt = modifiers.find(normalizedKey);
        if (modifierIt != modifiers.end())
        {
          modifierIt->second.isPressed = isPressed;
        }

        auto it = keyCodeMapping.find(normalizedKey);
        if (it == keyCodeMapping.end() && sdlEvent.key.scancode != SDL_SCANCODE_UNKNOWN)
        {
          SDL_Keycode unmodKey = SDL_GetKeyFromScancode(sdlEvent.key.scancode, SDL_KMOD_NONE, false);
          if (unmodKey >= 'A' && unmodKey <= 'Z')
            unmodKey = unmodKey - 'A' + 'a';
          it = keyCodeMapping.find(unmodKey);
        }

        if (it == keyCodeMapping.end())
        {
          std::cout << "Unknown scancode: " << sdlEvent.key.key << "\n";
          continue;
        }

        event.setType(isPressed ? Event::KeyDown : Event::KeyUp);
        auto modifiers = getSheModifiers();
        event.setModifiers(modifiers);
        it->second.isPressed = isPressed;
        auto scancode = static_cast<she::KeyScancode>(it->second.sheModifier);
        event.setScancode(scancode);
        if (isPressed)
        {
          lastScancode = scancode;
          lastScancodeSDL = sdlEvent.key.scancode;
        }
        if (sdlEvent.key.repeat)
        {
          event.setRepeat(sdlEvent.key.repeat);
        }
        keybuffer.push_back(event);
        if (modifiers & (she::kKeyCtrlModifier | she::kKeyCmdModifier))
        {
          if (unique_display)
            SDL_StopTextInput(unique_display->window());
          break;
        }
        else if (unique_display && !SDL_TextInputActive(unique_display->window()))
        {
          SDL_StartTextInput(unique_display->window());
        }
        continue;
      }

      case SDL_EVENT_DROP_FILE:
      {
        const std::string file(sdlEvent.drop.data);
        event.setType(Event::DropFiles);
        event.setFiles({file});
        // sdlEvent.drop.data is owned by SDL and freed with the event in
        // SDL3 - unlike SDL2's drop.file, it must NOT be SDL_free()'d here.
        return;
      }

      case SDL_EVENT_DROP_BEGIN:
      case SDL_EVENT_DROP_COMPLETE:
      case SDL_EVENT_DROP_POSITION:
      case SDL_EVENT_DROP_TEXT:
        continue;

        // CloseDisplay,
        // ResizeDisplay,
        // MouseEnter,
        // MouseLeave,
        // TouchMagnify,
      case SDL_EVENT_QUIT:
        event.setType(Event::CloseDisplay);
        return;

      case SDL_EVENT_TEXT_EDITING:
        continue;

      case SDL_EVENT_TEXT_INPUT:
      {
        if (!keybuffer.empty() && keybuffer.back().type() == Event::KeyDown && keybuffer.back().unicodeChar() == 0 &&
            keybuffer.back().scancode() == lastScancode)
        {
          keybuffer.pop_back();
        }
        std::string textString = sdlEvent.text.text;
        const base::utf8_const_iterator begin{textString.begin()};
        const base::utf8_const_iterator end{textString.end()};
        Event event;
        event.setModifiers(getSheModifiers());
        for (auto it = begin; it != end; ++it)
        {
          event.setType(Event::KeyDown);
          event.setUnicodeChar(*it);
          if (lastScancodeSDL > SDL_SCANCODE_UNKNOWN && lastScancodeSDL < SDL_SCANCODE_RETURN)
          {
            event.setScancode(lastScancode);
            lastScancodeSDL = SDL_SCANCODE_UNKNOWN;
          }
          keybuffer.push_back(event);
          event.setType(Event::KeyUp);
          keybuffer.push_back(event);
        }

        break;
      }

      case SDL_EVENT_KEYMAP_CHANGED:
      case SDL_EVENT_KEYBOARD_ADDED:
      case SDL_EVENT_KEYBOARD_REMOVED:
      case SDL_EVENT_MOUSE_ADDED:
      case SDL_EVENT_MOUSE_REMOVED:
      case SDL_EVENT_CLIPBOARD_UPDATE:
        continue;

      default:
        if (sdlEvent.type >= SDL_EVENT_WINDOW_FIRST && sdlEvent.type <= SDL_EVENT_WINDOW_LAST)
          continue; // Unhandled future SDL3 window event - don't spam.
        if (sdlEvent.type >= SDL_EVENT_DISPLAY_FIRST && sdlEvent.type <= SDL_EVENT_DISPLAY_LAST)
          continue; // Display hotplug/mode-change events - not acted on yet.
        std::cout << "Unknown event: " << static_cast<int>(sdlEvent.type) << "\n";
        continue;
      }
    }

    if (!keybuffer.empty())
    {
      event = keybuffer.front();
      keybuffer.pop_front();
      return;
    }
  }

  void queueEvent(const Event& event) override
  {
    trackQueuedEvent(event);
    m_events.push(event);
#ifdef __EMSCRIPTEN__
    g_bespritedWatchdogState[2].fetch_add(1u, std::memory_order_relaxed);
#endif
  }
  [[nodiscard]] bool hasQueuedEvents() const { return !m_events.empty(); }

private:
  base::concurrent_queue<Event> m_events;
};

EventQueue* EventQueue::instance()
{
  static SDL3EventQueue g_queue;
  return &g_queue;
}

class SDL3System : public CommonSystem
{
public:
  SDL3System() { g_instance = this; }

  Clipboard* clipboard() override { return &m_clipboard; }

  ~SDL3System() override
  {
    shutdown = true;
    wakeWorker();
    if (mainThread.joinable())
      mainThread.join();
    SDL_Quit();
    g_instance = nullptr;
  }

  SDL3Clipboard m_clipboard;
  std::atomic<bool> shutdown{false};
  std::thread mainThread;
  std::thread::id mainThreadId;
  std::thread::id gfxThreadId;
  std::mutex gfxMutex;
  std::vector<std::function<void()>> gfxQueue;
  std::atomic<uint32_t> sleeping{0};
  std::atomic<bool> workerParked{false};
  bool refreshing = false;

  void wakeWorker()
  {
    sleeping.store(0, std::memory_order_release);
#ifdef __EMSCRIPTEN__
    emscripten_futex_wake(&sleeping, 1);
#else
    sleeping.notify_one();
#endif
  }

  bool isGfxThread() override { return std::this_thread::get_id() == gfxThreadId; }

  bool isMainThread() override { return std::this_thread::get_id() == mainThreadId; }

  void gfx(std::function<void()>&& func, bool sleep) override
  {
    if (isGfxThread())
    {
      func();
      return;
    }
    {
      std::lock_guard<std::mutex> lock(gfxMutex);
      gfxQueue.emplace_back(std::move(func));
    }
    if (sleep)
      waitForRefresh(true);
  }

  using Timestamp = std::chrono::high_resolution_clock::time_point;
  Timestamp start = std::chrono::high_resolution_clock::now();

  void sleep() override { waitForRefresh(false); }

  void waitForRefresh(bool synchronousGfx)
  {
    using namespace std::chrono_literals;
    if (shutdown)
      return;

    if (mainThreadId == gfxThreadId)
    {
      refresh();
      auto now = std::chrono::high_resolution_clock::now();

      // If the dispatching of messages was faster than 10 milliseconds,
      // it means that the process is not using a lot of CPU, so we can
      // wait the difference to cover those 10 milliseconds
      // sleeping. With this code we can avoid 100% CPU usage.
      auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(now - start);
      start = now;

      if (elapsed < 15ms)
        std::this_thread::sleep_for(15ms - elapsed);
    }
    else if (isMainThread())
    {
#ifdef __EMSCRIPTEN__
      g_bespritedWatchdogState[3].fetch_add(1u, std::memory_order_relaxed);
      g_bespritedWatchdogState[6].store(1u, std::memory_order_relaxed);
#endif
      // Arm the wait before publishing the park. A refresh can claim
      // the worker immediately and clear sleeping before we reach wait().
      sleeping.store(1, std::memory_order_release);
      workerParked.store(true, std::memory_order_release);
#ifdef __EMSCRIPTEN__
      // An input pump can finish between the last dequeue and parking.
      // Recheck after publishing sleep. Only one thread may claim this
      // park, so a refresh that already owns it finishes all gfx work
      // before the worker resumes. A synchronous gfx call must always wait.
      if (!synchronousGfx && static_cast<SDL3EventQueue*>(EventQueue::instance())->hasQueuedEvents() &&
          workerParked.exchange(false, std::memory_order_acq_rel))
        sleeping.store(0, std::memory_order_release);
#endif
      if (!shutdown.load(std::memory_order_acquire))
      {
#ifdef __EMSCRIPTEN__
        // libc++ uses timed polling for atomic::wait on this target. Park
        // on the shared word so a browser input pump can wake us directly.
        while (sleeping.load(std::memory_order_acquire))
          emscripten_futex_wait(&sleeping, 1, 100);
#else
        sleeping.wait(1);
#endif
      }
      workerParked.store(false, std::memory_order_release);
#ifdef __EMSCRIPTEN__
      g_bespritedWatchdogState[6].store(0u, std::memory_order_relaxed);
#endif
    }
  }

  std::function<int()> m_func;
  int run(std::function<int()>&& func) override
  {
    gfxThreadId = std::this_thread::get_id();
#ifndef __EMSCRIPTEN__
    mainThreadId = gfxThreadId;
    return func();
#else
    m_func = std::move(func);

    addEventListener("readFile",
                     [](void*)
                     {
                       // clang-format off
                       auto str = (char*)EM_ASM_PTR({ return stringToNewUTF8(event.detail.path); });
                       // clang-format on
                       std::string path = str;
                       free(str);
                       Event event;
                       event.setType(Event::DropFiles);
                       event.setFiles({path});
                       static_cast<SDL3EventQueue*>(EventQueue::instance())->queueEvent(event);
                       if (auto* sys = static_cast<SDL3System*>(g_instance))
                         sys->refresh(false);
                     });

    EM_ASM({ Module.projectFileReady?.(); });
    emscripten_set_main_loop(
        []
        {
          if (!cfginit())
            return;
          auto sys = static_cast<SDL3System*>(g_instance);
          sys->mainThread = std::thread{[]
                                        {
                                          auto sys = static_cast<SDL3System*>(g_instance);
                                          sys->mainThreadId = std::this_thread::get_id();
                                          sys->m_func();
                                        }};
          emscripten_cancel_main_loop();
            emscripten_set_main_loop(
                []
                {
                  g_bespritedWatchdogState[0].fetch_add(1u, std::memory_order_relaxed);
                  static double s_lastLoopMs = 0.0;
                  const double nowMs = emscripten_get_now();
                  if (nowMs - s_lastLoopMs < 4.0)
                    return;
                  s_lastLoopMs = nowMs;
                  patchEventListeners();
                  static_cast<SDL3System*>(g_instance)->refresh();
                },
                0, true);
        },
        0, true);
    return 0;
#endif
  }

  // Every browser wake must service synchronous gfx requests before
  // releasing the worker. A blur or file drop can arrive while the display
  // constructor is waiting for its window, or reenter us during SDL calls.
  void refresh(bool presentFrame = true)
  {
    if (refreshing)
      return;
    base::ScopedValue<bool> guard(refreshing, true, false);
    static_cast<SDL3EventQueue*>(EventQueue::instance())->refresh();
    if (!workerParked.exchange(false, std::memory_order_acq_rel))
    {
      if (presentFrame)
      {
        for (auto& entry : sdl::windowIdToDisplay)
          entry.second->present();
      }
      return;
    }
#ifdef __EMSCRIPTEN__
    int width = oldWidth;
    int height = oldHeight;
    if (presentFrame)
      sync_canvas_backing_size(&width, &height);
    if (width && height && (oldWidth != width || oldHeight != height) && !sdl::windowIdToDisplay.empty())
    {
      oldWidth = width;
      oldHeight = height;
      for (auto& entry : sdl::windowIdToDisplay)
      {
        auto display = entry.second;
        SDL_SetWindowSize(display->m_window, width, height);
        display->setWidth(width);
        display->setHeight(height);
        display->recreateSurface();
        Event event;
        event.setType(Event::ResizeDisplay);
        event.setDisplay(display);
        static_cast<SDL3EventQueue*>(EventQueue::instance())->queueEvent(event);
      }
    }
#endif
    std::vector<std::function<void()>> pendingGfx;
    {
      std::lock_guard<std::mutex> lock(gfxMutex);
      pendingGfx.swap(gfxQueue);
    }
    for (auto& fn : pendingGfx)
      fn();
    if (presentFrame)
      for (auto& entry : sdl::windowIdToDisplay)
        entry.second->present();
    // Wake the worker immediately to consume newly polled events.
    wakeWorker();
  }

  void activateApp() override
  {
    // Do nothing
  }

  void finishLaunching() override
  {
    // Do nothing
  }

  Capabilities capabilities() const override
  {
    return (Capabilities)(int(Capabilities::CanResizeDisplay) | int(Capabilities::GpuAccelerationSwitch));
  }

  EventQueue* eventQueue() override
  { // TODO remove this function
    return EventQueue::instance();
  }

  bool gpuAcceleration() const override { return SDL3Display::gpu; }

  void setGpuAcceleration(bool state) override
  {
    if (!unique_display)
      SDL3Display::gpu = state;
  }

  gfx::Size defaultNewDisplaySize() override { return {0, 0}; }

  gfx::Size desktopSize() override
  {
    // Reports the primary display's resolution in pixels (or in points on
    // platforms where the window is not created high-DPI aware). Returns
    // (0, 0) when SDL can't determine it or the video subsystem isn't up
    // yet.
    if (!SDL_WasInit(SDL_INIT_VIDEO))
      return {0, 0};
    SDL_DisplayID display = SDL_GetPrimaryDisplay();
    if (!display)
      return {0, 0};
    const SDL_DisplayMode* mode = SDL_GetDesktopDisplayMode(display);
    if (!mode)
      return {0, 0};
    return {mode->w, mode->h};
  }

  std::vector<std::string> preferredLanguages() override
  {
#if defined(__linux__) && !defined(__ANDROID__)
    // SDL doesn't follow the precedence of the locale variables.
    auto fromEnv = languages_from_env(std::getenv("LANGUAGE"), std::getenv("LC_ALL"), std::getenv("LC_MESSAGES"),
                                      std::getenv("LANG"));
    if (!fromEnv.empty())
      return fromEnv;
#endif
    std::vector<std::string> languages;
    if (SDL_Locale** locales = SDL_GetPreferredLocales(nullptr))
    {
      for (SDL_Locale** it = locales; *it; ++it)
        languages.emplace_back((*it)->language);
      SDL_free(locales);
    }
    return languages;
  }

  Display* defaultDisplay() override { return unique_display; }

  Display* createDisplay(int width, int height, int scale) override
  {
    // LOG("Creating display %dx%d (scale = %d)\n", width, height, scale);
    return new SDL3Display(width, height, scale);
  }

  Surface* createSurface(int width, int height) override
  {
    return new SDL3Surface(width, height, SDL3Surface::DeleteAndDestroy);
  }

  Surface* createRgbaSurface(int width, int height) override
  {
    return new SDL3Surface(width, height, 32, SDL3Surface::DeleteAndDestroy);
  }

  std::vector<uint8_t> encodeSurfaceAsPNG(Surface* s) override
  {
    auto surface = static_cast<SDL3Surface*>(s);
    // The stream grows as needed, so the output size is uncapped. A chunk
    // near the raw image size keeps reallocs to a few even for big images.
    Sint64 chunk = surface->width() * (Sint64)surface->height() * 2;
    if (chunk < 1024)
      chunk = 1024;
    const std::shared_ptr<SDL_IOStream> rops{SDL_IOFromDynamicMem(), [](auto* rops) { SDL_CloseIO(rops); }};
    if (!rops)
      return {};
    auto props = SDL_GetIOProperties(rops.get());
    SDL_SetNumberProperty(props, SDL_PROP_IOSTREAM_DYNAMIC_CHUNKSIZE_NUMBER, chunk);
    if (!IMG_SavePNG_IO(static_cast<SDL_Surface*>(surface->nativeHandle()), rops.get(), false))
    {
      std::string msg = std::string{"Failed to encode PNG: "} + SDL_GetError();
      if (g_instance && g_instance->logger())
        g_instance->logger()->logError(msg.c_str());
      return {};
    }
    auto* mem = SDL_GetPointerProperty(props, SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER, nullptr);
    Sint64 size = SDL_TellIO(rops.get());
    if (!mem || size <= 0)
      return {};
    return std::vector<uint8_t>(static_cast<uint8_t*>(mem), static_cast<uint8_t*>(mem) + (size_t)size);
  }

  Surface* loadSurface(const char* filename) override
  {
    SDL_Surface* bmp = IMG_Load(filename);
    if (!bmp)
      throw std::runtime_error(std::string{"Error loading image "} + filename);
    return new SDL3Surface(bmp, SDL3Surface::DeleteAndDestroy);
  }

  Surface* loadRgbaSurface(const char* filename) override
  {
    SDL_Surface* bmp = IMG_Load(filename);
    if (!bmp)
      throw std::runtime_error(std::string{"Error loading image "} + filename);
    const SDL_PixelFormatDetails* details = SDL_GetPixelFormatDetails(bmp->format);
    if (details && details->bits_per_pixel < 32)
    {
      auto copy = SDL_ConvertSurface(bmp, SDL_PIXELFORMAT_RGBA8888);
      if (!copy)
        throw std::runtime_error(std::string{"Error converting image "} + filename);
      SDL_DestroySurface(bmp);
      bmp = copy;
    }
    return new SDL3Surface(bmp, SDL3Surface::DeleteAndDestroy);
  }
};

System* create_system()
{
  return new SDL3System();
}

System* instance()
{
  return g_instance;
}

void error_message(const char* msg)
{
  if (g_instance && g_instance->logger())
    g_instance->logger()->logError(msg);
  SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, PACKAGE, msg, nullptr);
}

int scancode_to_ascii(KeyScancode scancode)
{
  auto it = reverseKeyCodeMapping.find(scancode);
  if (it == reverseKeyCodeMapping.end())
    return 0;
  return it->second->ascii;
}

bool is_key_pressed(KeyScancode scancode)
{
  auto it = reverseKeyCodeMapping.find(scancode);
  if (it != reverseKeyCodeMapping.end())
  {
    return it->second->isPressed;
  }
  return false;
}

void set_input_rect(const gfx::Rect& rect)
{
  if (!unique_display)
    return;
#ifdef __EMSCRIPTEN__
  MAIN_THREAD_ASYNC_EM_ASM(
      {
        if (Module.setTextRect)
          Module.setTextRect($0, $1, $2, $3, $4);
      },
      rect.x, rect.y, rect.w, rect.h, unique_display->scale());
#else
  auto window = unique_display->window();
  if (rect.isEmpty())
  {
    SDL_StopTextInput(window);
    return;
  }
  // Surface pixels / UI scale -> window points.
  const float k = static_cast<float>(unique_display->scale()) / unique_display->pixelDensity();
  const SDL_Rect sdlRect{.x = static_cast<int>(rect.x * k),
                         .y = static_cast<int>(rect.y * k),
                         .w = static_cast<int>(rect.w * k),
                         .h = static_cast<int>(rect.h * k)};
  SDL_SetTextInputArea(window, &sdlRect, 0);
  SDL_StartTextInput(window);
#endif
}

void clear_keyboard_buffer()
{
  keybuffer.clear();
}

#ifdef __EMSCRIPTEN__
extern "C" EMSCRIPTEN_KEEPALIVE void pumpBrowserInput()
{
  if (g_instance && !sdl::windowIdToDisplay.empty())
    static_cast<SDL3System*>(g_instance)->refresh(false);
}

extern "C" EMSCRIPTEN_KEEPALIVE int presentPendingDisplay()
{
  int presented = 0;
  if (g_instance && !sdl::windowIdToDisplay.empty())
  {
    for (auto& entry : sdl::windowIdToDisplay)
    {
      if (entry.second->hasPendingPresent())
      {
        if (entry.second->tryPresentMainThread())
          presented = 1;
      }
    }
  }
  return presented;
}

extern "C" EMSCRIPTEN_KEEPALIVE void notifyBrowserFocusLost()
{
  {
    std::lock_guard<std::mutex> lock(g_pointerEngineMutex);
    pointerGestureEngine().reset(emscripten_get_now());
  }
  if (auto* q = static_cast<SDL3EventQueue*>(EventQueue::instance()))
    q->releaseAllInputsOnFocusLoss();
  if (auto* sys = static_cast<SDL3System*>(g_instance))
    sys->refresh(false);
}
#endif

} // namespace she

// It must be defined by the user program code.
extern int app_main(int argc, char* argv[]);

int main(const int argc, char* argv[])
{
  // --batch and --shell never start the UI; use SDL's dummy video driver
  // so no real display is needed. Keep a user-set SDL_VIDEODRIVER value.
  for (int i = 1; i < argc; ++i)
  {
    if (SDL_strcmp(argv[i], "--batch") == 0 || SDL_strcmp(argv[i], "-b") == 0 || SDL_strcmp(argv[i], "--shell") == 0)
    {
      SDL_setenv_unsafe("SDL_VIDEODRIVER", "dummy", 0);
      break;
    }
  }

#ifdef SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR
  SDL_SetHint(SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR, "0");
#endif
  SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "1");

  // SDL_WINDOWS_DPI_AWARENESS was removed in SDL3: it is always
  // per-monitor-v2 aware on Windows now (see #261).

  // SDL3 applies Shift/Caps Lock to the reported keycode by default (e.g.
  // Shift+1 yields SDLK_EXCLAIM, not SDLK_1), which keyCodeMapping doesn't
  // know about and would silently drop. "unmodified" restores SDL2's
  // behavior of reporting the base, unshifted keycode (see #262).
  SDL_SetHint(SDL_HINT_KEYCODE_OPTIONS, "unmodified");

  // Pen input already reaches getEventInternal() as real SDL_EVENT_PEN_*
  // events (pressure) plus synthesized SDL_EVENT_MOUSE_* events (position/
  // clicks, SDL_HINT_PEN_MOUSE_EVENTS, left at its default-enabled value).
  // Also synthesizing touch events for the same pen input would fight the
  // existing SDL_EVENT_FINGER_MOTION-based pressure tracking above with a
  // second, less precise pressure value - see #263 (R5).
  SDL_SetHint(SDL_HINT_PEN_TOUCH_EVENTS, "0");

  // Fingers and styluses go through PointerGestureEngine on Emscripten and
  // direct touchscreens on native SDL3.
  SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
#ifdef __EMSCRIPTEN__
  SDL_SetHint(SDL_HINT_PEN_MOUSE_EVENTS, "0");
#endif

#if defined(__linux__) && !defined(__ANDROID__)
  // Prefer a native Wayland window over XWayland when running in a Wayland
  // session (XWayland lacks e.g. drag&drop, see #145), falling back to X11.
  // An explicit SDL video driver env var still takes precedence over this.
  if (std::getenv("WAYLAND_DISPLAY"))
    SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "wayland,x11");
#endif

  if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS))
  {
    std::cerr << "Critical: Could not initialize SDL3 (" << SDL_GetError() << "). Aborting.\n";
    return -1;
  }
  // IMG_Init()/IMG_Quit() were removed in SDL3_image: loaders are
  // initialized/torn down automatically as needed.
  SDL_SetEventEnabled(SDL_EVENT_FINGER_MOTION, true);
  return app_main(argc, argv);
}
