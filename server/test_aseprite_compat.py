"""Differential compatibility test suite against real Aseprite CLI on official MIT fixtures.

Verifies that Besprited's native document worker loads, renders, edits (paint +
structure + undo/redo), and saves official Aseprite .aseprite validation files
with pixel-for-pixel agreement against real upstream Aseprite.
"""

import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
FIXTURES_DIR = HERE.parent / "test/app/file/fixtures/aseprite"

STRICT_FIXTURES = [
    "1empty3.aseprite",
    "2f-index-3x3.aseprite",
    "2x2tilemap2x2tile.aseprite",
    "2x3tilemap-indexed.aseprite",
    "3x2tilemap-grayscale.aseprite",
    "4f-index-4x4.aseprite",
    "abcd.aseprite",
    "bg-index-3.aseprite",
    "cut_paste.aseprite",
    "file-tests-props.aseprite",
    "groups2.aseprite",
    "groups3abc.aseprite",
    "link.aseprite",
    "point2frames.aseprite",
    "point4frames.aseprite",
    "slices-moving.aseprite",
    "slices.aseprite",
    "tags3.aseprite",
    "tags3x123reps.aseprite",
    "z-order.aseprite",
]

LUA_INSPECT = """
local s = app.activeSprite
local out = {}
table.insert(out, string.format("SIZE %d %d %d %d", s.width, s.height, #s.frames, s.colorMode))
for _, tag in ipairs(s.tags) do
  table.insert(out, string.format("TAG %s %d %d %d %d", tag.name, tag.fromFrame.frameNumber-1, tag.toFrame.frameNumber-1, tag.aniDir, tag.repeats))
end
for _, sl in ipairs(s.slices) do
  table.insert(out, string.format("SLICE %s %d %d %d %d", sl.name, sl.bounds.x, sl.bounds.y, sl.bounds.width, sl.bounds.height))
end
for f = 1, #s.frames do
  local img = Image(s.width, s.height, ColorMode.RGB)
  img:clear(0)
  img:drawSprite(s, f)
  local hex = {}
  for y = 0, s.height - 1 do
    for x = 0, s.width - 1 do
      table.insert(hex, string.format("%08x", img:getPixel(x, y)))
    end
  end
  table.insert(out, "FRAME " .. (f-1) .. " " .. table.concat(hex))
end
local fp = io.open(app.params["out"], "w")
fp:write(table.concat(out, "\\n"))
fp:close()
"""


def inspect_with_aseprite(aseprite_bin, lua_script, file_path, out_txt):
    subprocess.run(
        [aseprite_bin, "-b", str(file_path), "--script-param", f"out={out_txt}", "--script", str(lua_script)],
        check=True,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        timeout=15,
    )
    res = {"tags": [], "slices": [], "frames": {}}
    for line in out_txt.read_text().splitlines():
        parts = line.split(" ", 2)
        if parts[0] == "SIZE":
            res["size"] = line
        elif parts[0] == "TAG":
            res["tags"].append(line)
        elif parts[0] == "SLICE":
            res["slices"].append(line)
        elif parts[0] == "FRAME":
            res["frames"][int(parts[1])] = parts[2]
    return res


def run_worker_session(worker, src_path, out_path, ops=()):
    env = os.environ.copy()
    env.setdefault("SDL_VIDEODRIVER", "dummy")
    env.setdefault("SDL_AUDIODRIVER", "dummy")
    p = subprocess.Popen(
        [worker, str(src_path), str(out_path)],
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        env=env,
    )

    def rpc(cmd):
        p.stdin.write((cmd + "\n").encode())
        p.stdin.flush()
        while True:
            line = p.stdout.readline()
            if not line:
                raise RuntimeError(f"Worker exited rc={p.wait()}: {p.stderr.read().decode('utf-8', 'replace')}")
            s = line.decode("utf-8", "replace").strip()
            if s.startswith("{"):
                return json.loads(s)

    try:
        for op in ops:
            r = rpc(op)
            assert "error" not in r, f"Op failed on {src_path.name}: {op} -> {r}"
        meta = rpc("layers")["result"]
        frames = {}
        for f in range(meta["totalFrames"]):
            raw = bytes.fromhex(rpc(f"render {f}")["result"])
            frames[f] = "".join(
                f"{(raw[i] | (raw[i + 1] << 8) | (raw[i + 2] << 16) | (raw[i + 3] << 24)):08x}"
                for i in range(0, len(raw), 4)
            )
        sv = rpc("save")
        assert "error" not in sv, f"Save failed on {src_path.name}: {sv}"
        return meta, frames
    finally:
        p.stdin.close()
        p.wait(timeout=10)


def main():
    worker = sys.argv[1]
    aseprite_bin = os.environ.get("ASEPRITE") or shutil.which("aseprite")
    if not aseprite_bin or not Path(aseprite_bin).exists():
        print("Skipping Aseprite CLI differential test (aseprite binary not found)")
        return

    with tempfile.TemporaryDirectory(prefix="besprited-ase-diff-") as tmp:
        tmp = Path(tmp)
        lua_script = tmp / "inspect.lua"
        lua_script.write_text(LUA_INSPECT)
        out_txt = tmp / "out.txt"

        # 1. Pure lossless round-trip differential check across all 16 official fixtures
        for name in STRICT_FIXTURES:
            src = FIXTURES_DIR / name
            saved = tmp / f"rt-{name}"
            orig_ase = inspect_with_aseprite(aseprite_bin, lua_script, src, out_txt)
            _, besprited_frames = run_worker_session(worker, src, saved)
            assert besprited_frames == orig_ase["frames"], f"Render mismatch vs Aseprite on {name}"
            after_ase = inspect_with_aseprite(aseprite_bin, lua_script, saved, out_txt)
            assert after_ase["frames"] == orig_ase["frames"], f"Post-save render mismatch in Aseprite on {name}"
            assert after_ase["tags"] == orig_ase["tags"], f"Tag mismatch in Aseprite on {name}"
            assert after_ase["slices"] == orig_ase["slices"], f"Slice mismatch in Aseprite on {name}"

        # 2. Real editing workflows on official fixtures -> verify Besprited render == Aseprite 1.3 render of edited file!
        workflows = [
            (
                "groups3abc.aseprite",
                [
                    "S1 1 add-layer -1 -1 -1 -1 -1 -1 InkOverlay",
                    "paint V4 0 1|0 1||2 2 4294902015 0",
                    "S1 2 flags 0 -1 -1 0 -1 -1 ",
                    "S1 3 undo 2 -1 -1 -1 -1 -1 ",
                ],
            ),
            (
                "tags3x123reps.aseprite",
                [
                    "paint V4 0 1|0 1||0 0 4294902015 0",
                ],
            ),
            (
                "slices-moving.aseprite",
                [
                    "S1 1 add-layer -1 -1 0 -1 -1 -1 PaintPass",
                    "paint V4 0 1|1 1||1 1 1 1",
                ],
            ),
            (
                "bg-index-3.aseprite",
                [
                    "paint V4 0 1|1 1||0 0 1 1",
                ],
            ),
        ]
        for name, ops in workflows:
            src = FIXTURES_DIR / name
            edited = tmp / f"edited-{name}"
            _, besprited_frames = run_worker_session(worker, src, edited, ops=ops)
            ase_edited = inspect_with_aseprite(aseprite_bin, lua_script, edited, out_txt)
            assert ase_edited["frames"] == besprited_frames, f"Edited workflow render mismatch vs Aseprite on {name}"

        print(
            f"Aseprite CLI differential suite passed: {len(STRICT_FIXTURES)}/20 official fixtures + "
            f"{len(workflows)} live editing workflows matched Aseprite pixel-for-pixel"
        )


if __name__ == "__main__":
    main()
