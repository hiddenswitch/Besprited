const assert = require("node:assert/strict");
const { execFileSync } = require("node:child_process");
const fs = require("node:fs");
const http = require("node:http");
const os = require("node:os");
const path = require("node:path");

const extraModules = path.resolve(__dirname, "../../../besprited-mcp/node_modules");
if (fs.existsSync(extraModules) && !module.paths.includes(extraModules)) {
  module.paths.push(extraModules);
}

const { chromium } = require("playwright-core");
const { PNG } = require("pngjs");

const webDir = path.resolve(
  process.argv[2] || process.env.BESPRITED_DIR || path.resolve(__dirname, "../../build/web/bin")
);
const aseprite = process.env.ASEPRITE || "aseprite";
const chromeExecutable = process.env.CHROMIUM || "/usr/bin/google-chrome";

const BG = [24, 34, 62, 255];
const CYAN = [18, 224, 198, 255];

function makeFixtureAseprite(tmpDir) {
  const width = 64;
  const height = 64;
  const png = new PNG({ width, height });
  for (let y = 0; y < height; y++) {
    for (let x = 0; x < width; x++) {
      const idx = (y * width + x) * 4;
      // 10x10 cyan landmark so integer zooms produce exact multiples of 10px (10, 20, 30, 40, ...)
      const inCyan = x >= 27 && x < 37 && y >= 27 && y < 37;
      const c = inCyan ? CYAN : BG;
      png.data[idx] = c[0];
      png.data[idx + 1] = c[1];
      png.data[idx + 2] = c[2];
      png.data[idx + 3] = c[3];
    }
  }
  const pngPath = path.join(tmpDir, "fixture.png");
  const asePath = path.join(tmpDir, "fixture.aseprite");
  fs.writeFileSync(pngPath, PNG.sync.write(png));
  execFileSync(aseprite, ["-b", pngPath, "--save-as", asePath]);
  return fs.readFileSync(asePath);
}

function measureColorBounds(image, rgba, region) {
  let count = 0;
  let minX = Infinity;
  let minY = Infinity;
  let maxX = -Infinity;
  let maxY = -Infinity;
  const x0 = region ? region.x0 : 0;
  const y0 = region ? region.y0 : 0;
  const x1 = region ? region.x1 : image.width;
  const y1 = region ? region.y1 : image.height;
  for (let y = y0; y < y1; y++) {
    for (let x = x0; x < x1; x++) {
      const i = (y * image.width + x) * 4;
      if (
        image.data[i] === rgba[0] &&
        image.data[i + 1] === rgba[1] &&
        image.data[i + 2] === rgba[2] &&
        image.data[i + 3] === rgba[3]
      ) {
        count++;
        if (x < minX) minX = x;
        if (y < minY) minY = y;
        if (x > maxX) maxX = x;
        if (y > maxY) maxY = y;
      }
    }
  }
  if (!count) return null;
  return {
    count,
    minX,
    minY,
    maxX,
    maxY,
    width: maxX - minX + 1,
    height: maxY - minY + 1,
    centerX: Math.round((minX + maxX) / 2),
    centerY: Math.round((minY + maxY) / 2),
  };
}

const hostHtml = (spriteBase64) => `<!doctype html>
<meta charset="utf-8">
<body style="margin:0;width:100vw;height:100vh;overflow:hidden">
<iframe id="editor" src="/besprited.html" style="border:0;width:100vw;height:100vh;display:block"></iframe>
<script>
const initial = Uint8Array.from(atob(${JSON.stringify(spriteBase64)}), c => c.charCodeAt(0)).buffer;
const frame = document.getElementById("editor");
window.mountBridge = () => {
  const channel = new MessageChannel();
  const pending = new Map();
  let seq = 0;
  window.operation = (command) => new Promise((resolve, reject) => {
    const id = "op-" + (++seq);
    const timer = setTimeout(() => { pending.delete(id); reject(new Error("timeout")); }, 15000);
    pending.set(id, {
      resolve: (v) => { clearTimeout(timer); resolve(v); },
      reject: (e) => { clearTimeout(timer); reject(e); },
    });
    channel.port1.postMessage({ ...command, id, type: "editor-operation" });
  });
  channel.port1.onmessage = ({ data }) => {
    if (data.type === "ready") {
      const copy = initial.slice(0);
      channel.port1.postMessage({ type: "open", bytes: copy }, [copy]);
    } else if (data.type === "save" || data.type === "save-copy") {
      channel.port1.postMessage({ type: "saved", id: data.id });
    } else if (data.type === "operation-frame") {
      const p = pending.get(data.id);
      pending.delete(data.id);
      if (p) p.resolve(Array.from(new Uint8Array(data.bytes)));
    } else if (data.type === "operation-failed") {
      const p = pending.get(data.id);
      pending.delete(data.id);
      if (p) p.reject(new Error(data.message));
    }
  };
  frame.contentWindow.postMessage({ type: "besprited:connect" }, location.origin, [channel.port2]);
};
frame.addEventListener("load", () => window.mountBridge());
</script>
</body>`;

async function waitForOpenCapture(page) {
  await page.waitForFunction(
    () =>
      typeof window.operation === "function" &&
      document.getElementById("editor")?.contentWindow?.Module?.projectFileReady
  );
  for (let i = 0; i < 60; i++) {
    try {
      const bytes = await page.evaluate(() => window.operation({ action: "capture" }));
      const img = PNG.sync.read(Buffer.from(bytes));
      if (measureColorBounds(img, CYAN)) return img;
    } catch {}
    await page.waitForTimeout(100);
  }
  throw new Error("Editor did not display fixture sprite");
}

async function capturePng(page) {
  const bytes = await page.evaluate(() => window.operation({ action: "capture" }));
  return PNG.sync.read(Buffer.from(bytes));
}

async function getPointerState(page) {
  return page.evaluate(() => {
    const win = document.getElementById("editor").contentWindow;
    return win.Module.getPointerEngineState();
  });
}

(async () => {
  const tmp = fs.mkdtempSync(path.join(os.tmpdir(), "besprited-touch-pinch-"));
  const fixtureBytes = makeFixtureAseprite(tmp);
  const pageHtml = hostHtml(fixtureBytes.toString("base64"));

  const server = http.createServer((req, res) => {
    res.setHeader("Cross-Origin-Opener-Policy", "same-origin");
    res.setHeader("Cross-Origin-Embedder-Policy", "require-corp");
    res.setHeader("Cache-Control", "no-store");
    if (req.url === "/") {
      res.setHeader("Content-Type", "text/html; charset=utf-8");
      res.end(pageHtml);
      return;
    }
    const file = path.join(webDir, path.basename(req.url));
    if (!fs.existsSync(file)) {
      res.writeHead(404).end();
      return;
    }
    const mime = {
      ".wasm": "application/wasm",
      ".html": "text/html; charset=utf-8",
      ".js": "text/javascript; charset=utf-8",
    };
    res.setHeader("Content-Type", mime[path.extname(file)] || "application/octet-stream");
    fs.createReadStream(file).pipe(res);
  });

  await new Promise((resolve) => server.listen(0, "127.0.0.1", resolve));
  const baseUrl = `http://127.0.0.1:${server.address().port}`;

  let browser;
  try {
    browser = await chromium.launch({
      executablePath: chromeExecutable,
      args: ["--use-gl=angle", "--use-angle=swiftshader", "--enable-unsafe-swiftshader"],
    });

    const context = await browser.newContext({ viewport: { width: 920, height: 560 } });
    const page = await context.newPage();
    await page.goto(baseUrl);

    const mainRegion = { x0: 180, y0: 40, x1: 680, y1: 440 };
    const initialImg = await waitForOpenCapture(page);
    const initialCyan = measureColorBounds(initialImg, CYAN, mainRegion);
    assert.ok(initialCyan, "initial cyan landmark measured");
    const baseZoom = initialCyan.width / 10;
    assert.equal(baseZoom, Math.round(baseZoom), `Initial zoom should be an integer multiple (cyan=${initialCyan.width}px)`);

    // 1. TOUCHSCREEN TWO-FINGER PAN (phones / iPads)
    await page.evaluate(({ cx, cy }) => {
      const win = document.getElementById("editor").contentWindow;
      const canvas = win.document.getElementById("canvas");
      const send = (type, id, x, y, primary) => {
        canvas.dispatchEvent(
          new win.PointerEvent(type, {
            pointerType: "touch",
            pointerId: id,
            isPrimary: primary,
            clientX: x,
            clientY: y,
            pressure: type === "pointerup" ? 0 : 1,
            bubbles: true,
            cancelable: true,
          })
        );
      };
      send("pointerdown", 10, cx - 50, cy, true);
      send("pointerdown", 11, cx + 50, cy, false);
      // Pan both fingers right (+60) and down (+40) with constant 100px distance
      for (let step = 1; step <= 4; step++) {
        const dx = (60 * step) / 4;
        const dy = (40 * step) / 4;
        send("pointermove", 10, cx - 50 + dx, cy + dy, true);
        send("pointermove", 11, cx + 50 + dx, cy + dy, false);
      }
    }, { cx: initialCyan.centerX, cy: initialCyan.centerY });
    await page.waitForTimeout(80);
    const duringPanState = await getPointerState(page);
    assert.equal(duringPanState.activeTouchCount, 2);
    assert.equal(duringPanState.gestureKind, "two-finger-pan");
    assert.equal(duringPanState.pinchActive, false);

    await page.evaluate(({ cx, cy }) => {
      const win = document.getElementById("editor").contentWindow;
      const canvas = win.document.getElementById("canvas");
      for (const [id, x] of [[10, cx + 10], [11, cx + 110]]) {
        canvas.dispatchEvent(
          new win.PointerEvent("pointerup", {
            pointerType: "touch",
            pointerId: id,
            clientX: x,
            clientY: cy + 40,
            pressure: 0,
            bubbles: true,
            cancelable: true,
          })
        );
      }
    }, { cx: initialCyan.centerX, cy: initialCyan.centerY });
    await page.waitForTimeout(80);
    const afterTouchPanImg = await capturePng(page);
    const afterTouchPanCyan = measureColorBounds(afterTouchPanImg, CYAN, mainRegion);
    assert.ok(afterTouchPanCyan, "cyan visible after 2-finger pan");
    assert.equal(afterTouchPanCyan.width, initialCyan.width, "2-finger pan must NOT change zoom");
    assert.ok(
      afterTouchPanCyan.centerX > initialCyan.centerX + 20 && afterTouchPanCyan.centerY > initialCyan.centerY + 15,
      `Expected 2-finger drag right+down to pan canvas right+down (${initialCyan.centerX},${initialCyan.centerY} -> ${afterTouchPanCyan.centerX},${afterTouchPanCyan.centerY})`
    );
    console.log("1/5 Touchscreen 2-finger pan passed");

    // 2. TOUCHSCREEN TWO-FINGER PINCH -> NATURALISTIC FRACTIONAL ZOOM -> INTEGER SNAP ON RELEASE
    const pinchStart = afterTouchPanCyan;
    const startScale = pinchStart.width / 10; // integer zoom (e.g. 4x)
    const targetFracFactor = (startScale + 0.42) / startScale; // e.g. 4.42x (clearly fractional, should snap to 4x or let's pick +0.62 -> snaps to startScale + 1!)
    const targetUpFactor = (startScale + 0.62) / startScale;
    const half0 = 60;
    const half1 = Math.round(half0 * targetUpFactor);

    await page.evaluate(({ cx, cy, h0, h1 }) => {
      const win = document.getElementById("editor").contentWindow;
      const canvas = win.document.getElementById("canvas");
      const send = (type, id, x, y, primary) => {
        canvas.dispatchEvent(
          new win.PointerEvent(type, {
            pointerType: "touch",
            pointerId: id,
            isPrimary: primary,
            clientX: x,
            clientY: y,
            pressure: type === "pointerup" ? 0 : 1,
            bubbles: true,
            cancelable: true,
          })
        );
      };
      send("pointerdown", 20, cx - h0, cy, true);
      send("pointerdown", 21, cx + h0, cy, false);
      for (let i = 1; i <= 5; i++) {
        const h = h0 + ((h1 - h0) * i) / 5;
        send("pointermove", 20, cx - h, cy, true);
        send("pointermove", 21, cx + h, cy, false);
      }
    }, { cx: pinchStart.centerX, cy: pinchStart.centerY, h0: half0, h1: half1 });
    await page.waitForTimeout(80);

    const midPinchState = await getPointerState(page);
    assert.equal(midPinchState.activeTouchCount, 2);
    assert.equal(midPinchState.pinchActive, true);
    assert.equal(midPinchState.gestureKind, "two-finger-pinch-pan");

    const midPinchImg = await capturePng(page);
    const midPinchCyan = measureColorBounds(midPinchImg, CYAN, mainRegion);
    assert.ok(midPinchCyan, "cyan visible during fractional pinch");
    // Must show naturalistic fractional size strictly between startScale*10 and (startScale+1)*10!
    assert.ok(
      midPinchCyan.width > startScale * 10 + 1 && midPinchCyan.width < (startScale + 1) * 10 - 1,
      `Expected fractional zoom width strictly between ${startScale * 10} and ${(startScale + 1) * 10}, got ${midPinchCyan.width}`
    );

    // Release fingers -> MUST snap cleanly to nearest integer zoom (startScale + 1)!
    await page.evaluate(({ cx, cy, h1 }) => {
      const win = document.getElementById("editor").contentWindow;
      const canvas = win.document.getElementById("canvas");
      for (const [id, x] of [[20, cx - h1], [21, cx + h1]]) {
        canvas.dispatchEvent(
          new win.PointerEvent("pointerup", {
            pointerType: "touch",
            pointerId: id,
            clientX: x,
            clientY: cy,
            pressure: 0,
            bubbles: true,
            cancelable: true,
          })
        );
      }
    }, { cx: pinchStart.centerX, cy: pinchStart.centerY, h1: half1 });
    await page.waitForTimeout(100);

    const postPinchState = await getPointerState(page);
    assert.equal(postPinchState.pinchActive, false);
    assert.equal(postPinchState.activeTouchCount, 0);

    const snappedImg = await capturePng(page);
    const snappedCyan = measureColorBounds(snappedImg, CYAN, mainRegion);
    assert.ok(snappedCyan, "cyan visible after snap");
    assert.equal(
      snappedCyan.width,
      (startScale + 1) * 10,
      `Expected pinch release to snap cleanly to integer zoom ${(startScale + 1) * 100}% (${(startScale + 1) * 10}px), got ${snappedCyan.width}px`
    );
    console.log(
      `2/5 Touchscreen pinch fractional (${midPinchCyan.width}px) -> integer snap (${snappedCyan.width}px = ${(startScale + 1) * 100}%) passed`
    );

    // 3. LAPTOP TOUCHPAD TWO-FINGER PAN (WheelEvent with 2D / small pixel deltas)
    const beforePadPanCyan = snappedCyan;
    await page.evaluate(({ cx, cy }) => {
      const win = document.getElementById("editor").contentWindow;
      const canvas = win.document.getElementById("canvas");
      for (let i = 0; i < 4; i++) {
        canvas.dispatchEvent(
          new win.WheelEvent("wheel", {
            clientX: cx,
            clientY: cy,
            deltaX: 12,
            deltaY: 15,
            deltaMode: 0,
            bubbles: true,
            cancelable: true,
          })
        );
      }
    }, { cx: beforePadPanCyan.centerX, cy: beforePadPanCyan.centerY });
    await page.waitForTimeout(100);
    const padPanState = await getPointerState(page);
    assert.equal(padPanState.lastWheelClassification, "touchpad-pan");
    const afterPadPanCyan = measureColorBounds(await capturePng(page), CYAN, mainRegion);
    assert.ok(afterPadPanCyan, "cyan visible after touchpad 2-finger pan");
    assert.equal(afterPadPanCyan.width, beforePadPanCyan.width, "touchpad 2-finger pan must NOT change zoom");
    assert.ok(
      afterPadPanCyan.centerX < beforePadPanCyan.centerX - 15 &&
        afterPadPanCyan.centerY < beforePadPanCyan.centerY - 15,
      `Expected touchpad scroll (+12,+15) to pan viewport down/right (sprite moves up/left): (${beforePadPanCyan.centerX},${beforePadPanCyan.centerY} -> ${afterPadPanCyan.centerX},${afterPadPanCyan.centerY})`
    );
    console.log("3/5 Laptop touchpad 2-finger pan passed");

    // 4. LAPTOP TOUCHPAD PINCH (WheelEvent ctrlKey=true without physical Ctrl) -> FRACTIONAL -> IDLE SNAP
    const padZoomStart = afterPadPanCyan;
    const padStartScale = padZoomStart.width / 10; // integer zoom (e.g. 5x)
    // Pinch OUT slightly (deltaY > 0 -> scale down ~0.35 of an integer step so it's fractional mid-gesture
    // and snaps cleanly back to padStartScale on release!)
    const dyTotal = -Math.log((padStartScale - 0.35) / padStartScale) / 0.01;
    await page.evaluate(({ cx, cy, dy }) => {
      const win = document.getElementById("editor").contentWindow;
      const canvas = win.document.getElementById("canvas");
      canvas.dispatchEvent(
        new win.WheelEvent("wheel", {
          clientX: cx,
          clientY: cy,
          deltaX: 0,
          deltaY: dy,
          deltaMode: 0,
          ctrlKey: true,
          bubbles: true,
          cancelable: true,
        })
      );
    }, { cx: padZoomStart.centerX, cy: padZoomStart.centerY, dy: dyTotal });
    await page.waitForTimeout(45); // well before 170ms idle release timer!

    const midPadPinchState = await getPointerState(page);
    assert.equal(midPadPinchState.lastWheelClassification, "trackpad-pinch");
    assert.equal(midPadPinchState.pinchActive, true);
    const midPadPinchCyan = measureColorBounds(await capturePng(page), CYAN, mainRegion);
    assert.ok(
      midPadPinchCyan &&
        midPadPinchCyan.width < padStartScale * 10 - 1 &&
        midPadPinchCyan.width > (padStartScale - 1) * 10 + 1,
      `Expected fractional trackpad pinch width between ${(padStartScale - 1) * 10} and ${padStartScale * 10}, got ${midPadPinchCyan?.width}`
    );

    // Wait for pinch release idle timer (> 170ms) -> snaps cleanly back to integer zoom!
    await page.waitForTimeout(260);
    const postPadPinchState = await getPointerState(page);
    assert.equal(postPadPinchState.pinchActive, false);
    const snappedPadCyan = measureColorBounds(await capturePng(page), CYAN, mainRegion);
    assert.equal(
      snappedPadCyan.width,
      padStartScale * 10,
      `Expected trackpad pinch release to snap to integer ${padStartScale * 100}% (${padStartScale * 10}px), got ${snappedPadCyan.width}px`
    );
    console.log(
      `4/5 Laptop trackpad pinch fractional (${midPadPinchCyan.width}px) -> integer snap (${snappedPadCyan.width}px = ${padStartScale * 100}%) passed`
    );

    // 5. SAFARI NATIVE GESTURE EVENT (gesturestart / gesturechange / gestureend)
    const safStart = snappedPadCyan;
    const safStartScale = safStart.width / 10;
    const safScaleTarget = (safStartScale - 0.65) / safStartScale; // should snap down to safStartScale - 1!
    await page.evaluate(({ cx, cy, targetScale }) => {
      const win = document.getElementById("editor").contentWindow;
      const canvas = win.document.getElementById("canvas");
      const fire = (type, scale) => {
        const ev = new win.Event(type, { bubbles: true, cancelable: true });
        ev.scale = scale;
        ev.clientX = cx;
        ev.clientY = cy;
        canvas.dispatchEvent(ev);
      };
      fire("gesturestart", 1.0);
      fire("gesturechange", targetScale);
    }, { cx: safStart.centerX, cy: safStart.centerY, targetScale: safScaleTarget });
    await page.waitForTimeout(60);
    const midSafCyan = measureColorBounds(await capturePng(page), CYAN, mainRegion);
    assert.ok(
      midSafCyan && midSafCyan.width < safStartScale * 10 - 1 && midSafCyan.width > (safStartScale - 1) * 10 + 1,
      `Expected Safari gesturechange fractional zoom between ${(safStartScale - 1) * 10} and ${safStartScale * 10}, got ${midSafCyan?.width}`
    );

    await page.evaluate(({ cx, cy, targetScale }) => {
      const win = document.getElementById("editor").contentWindow;
      const canvas = win.document.getElementById("canvas");
      const ev = new win.Event("gestureend", { bubbles: true, cancelable: true });
      ev.scale = targetScale;
      ev.clientX = cx;
      ev.clientY = cy;
      canvas.dispatchEvent(ev);
    }, { cx: safStart.centerX, cy: safStart.centerY, targetScale: safScaleTarget });
    await page.waitForTimeout(80);
    const endSafCyan = measureColorBounds(await capturePng(page), CYAN, mainRegion);
    assert.equal(
      endSafCyan.width,
      (safStartScale - 1) * 10,
      `Expected Safari gestureend to snap cleanly to ${(safStartScale - 1) * 100}% (${(safStartScale - 1) * 10}px), got ${endSafCyan.width}px`
    );
    console.log(
      `5/5 Safari GestureEvent fractional (${midSafCyan.width}px) -> integer snap (${endSafCyan.width}px = ${(safStartScale - 1) * 100}%) passed`
    );

    await context.close();
  } finally {
    if (browser) await browser.close();
    server.closeAllConnections?.();
    server.close();
    fs.rmSync(tmp, { recursive: true, force: true });
  }
})().catch((err) => {
  console.error(err);
  process.exitCode = 1;
});
