"""Run behind an authenticated TLS ingress. One serialized native worker per file."""

import argparse
import asyncio
import base64
import fcntl
import hashlib
import json
import os
import re
import secrets
import sqlite3
import struct
import tempfile
import time
import zlib
from collections import defaultdict
from contextlib import suppress
from http import HTTPStatus
from pathlib import Path
from typing import NamedTuple
from urllib.parse import urlsplit

from telemetry import request_trace, worker_trace
from websockets.exceptions import ConnectionClosed
from websockets.legacy.server import serve


class PixelConflict(ValueError):
    def __init__(self, revision, frame, points):
        layer, y, x = points[0]
        super().__init__(f"Conflict at layer {layer}, pixel {x},{y}")
        self.revision = revision
        self.frame = frame
        self.ranges = []
        # Each run is [layer, y, x, length]. Sort only rejected operations.
        for layer, y, x in sorted(points):
            if self.ranges:
                last = self.ranges[-1]
                if last[0] == layer and last[1] == y and last[2] + last[3] == x:
                    last[3] += 1
                    continue
            self.ranges.append([layer, y, x, 1])


class UndoConflict(PixelConflict):
    pass


def digest(data):
    return hashlib.sha256(data).hexdigest()


SERVER_CAPABILITIES = ("slices-v1", "tilemaps-v1", "export-v1", "presence-v1")


def event_capabilities(event):
    """Return protocol capabilities required to replay a journal event."""
    structure = event.get("structure")
    if not isinstance(structure, str):
        return ()
    parts = structure.split(" ", 9)
    if len(parts) < 10 or parts[2] != "script":
        return ()
    tokens = parts[9].split()
    caps = []
    if "K" in tokens:
        caps.append("slices-v1")
    if "Z" in tokens:
        caps.append("tilemaps-v1")
    return tuple(caps)


def structure_digest(meta):
    # Preserve journal verification for documents created before indexed paint,
    # slices, or tilemaps metadata were added to DocumentEngine::layers.
    topology = {
        k: v
        for k, v in meta.items()
        if k not in ("transparentIndex", "slices", "tilesets")
    }
    return digest(json.dumps(topology, sort_keys=True).encode())


def png(width, height, rgba):
    def chunk(name, data):
        return (
            struct.pack(">I", len(data))
            + name
            + data
            + struct.pack(">I", zlib.crc32(name + data))
        )

    stride = width * 4
    if len(rgba) != height * stride:
        raise ValueError("Bad render size")
    rows = b"".join(b"\0" + rgba[i : i + stride] for i in range(0, len(rgba), stride))
    return base64.b64encode(
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(rows, 1))
        + chunk(b"IEND", b"")
    ).decode()


def encode(edit):
    groups = defaultdict(list)
    mixed = any(isinstance(p[3], dict) for p in edit["pixels"])
    for layer, x, y, color in edit["pixels"]:
        slot = isinstance(color, dict)
        value = color["paletteIndex"] if slot else color
        suffix = f" {int(slot)}" if mixed else ""
        groups[layer].append(f"{x} {y} {value}{suffix}")
    batches = []
    for layer, points in groups.items():
        for i in range(0, len(points), 16384):
            part = points[i : i + 16384]
            batches.append("\n".join([f"{layer} {len(part)}", "", *part]))
    if not 1 <= len(batches) <= 64:
        raise ValueError("Too many batches")
    version = "V3" if edit["native"] else "V4" if mixed else "V2"
    return "\n".join([f"{version} {edit['frame']} {len(batches)}", *batches])


def require_int(n, limit):
    if type(n) is not int or not 0 <= n <= limit:
        raise ValueError("Invalid integer")
    return n


class RasterCheckpoint(NamedTuple):
    revision: int
    digest: str
    data: bytes


class NativeWorker:
    def __init__(self, worker, state, initial):
        self.worker = worker
        self.state = state
        self.initial = initial
        self.initial_hash = digest(initial)
        self.proc = None
        self.cursor = 0
        self.last_response = None
        self.started_rpc = None

    async def launch(self, checkpoint=None):
        self.state.mkdir(parents=True, exist_ok=True, mode=0o700)
        self.cursor = checkpoint.revision if checkpoint else 0
        self.last_render = None
        source = self.state / "initial.aseprite"
        source.write_bytes(checkpoint.data if checkpoint else self.initial)
        self.output = self.state / "export.aseprite"
        self.proc = await asyncio.create_subprocess_exec(
            self.worker,
            str(source),
            str(self.output),
            stdin=asyncio.subprocess.PIPE,
            stdout=asyncio.subprocess.PIPE,
            env={
                **os.environ,
                "SDL_VIDEO_DRIVER": "dummy",
                "HOME": str(self.state),
                "XDG_CONFIG_HOME": str(self.state),
            },
            limit=64 * 1024 * 1024,
        )

        self.meta = await self.rpc("layers")
        self.structure_revision = 0
        self.image_ids = {}
        self.layer_ids = [f"original-layer-{i}" for i in range(self.meta["layerCount"])]
        self.frame_ids = [
            f"original-frame-{i}" for i in range(self.meta["totalFrames"])
        ]
        self.index_links()

    def index_links(self):
        # ASE links point to the earliest frame. Keep the image key even when
        # a frame move changes that frame, or deletion leaves just one link.
        for layer, frame, root in self.meta.get("links", []):
            key = (self.layer_ids[layer], self.frame_ids[frame])
            first = (self.layer_ids[layer], self.frame_ids[root])
            image = self.image_ids.get(first, self.image_ids.get(key, first[1]))
            self.image_ids[first] = self.image_ids[key] = image
        self.meta["linkedImages"] = [
            [layer, frame, self.image_ids[layer, frame]]
            for layer, frame in sorted(self.image_ids)
            if layer in self.layer_ids and frame in self.frame_ids
        ]
        self.meta["frameIds"] = self.frame_ids
        for layer in self.meta["layers"]:
            layer["id"] = self.layer_ids[layer["index"]]

    async def close(self):
        proc, self.proc = self.proc, None
        if not proc:
            return
        if proc.returncode is None:
            with suppress(ProcessLookupError):
                proc.terminate()
        # A stopped worker cannot process SIGTERM. Drain stdout as well as
        # reaping it, even when a render filled the pipe before timing out.
        try:
            await asyncio.wait_for(proc.communicate(), 1)
        except TimeoutError:
            with suppress(ProcessLookupError):
                proc.kill()
            await asyncio.wait_for(proc.communicate(), 3)

    async def rpc(self, line):
        self.started_rpc = time.monotonic()
        try:
            with worker_trace(line):
                return await self.exchange(line)
        finally:
            self.started_rpc = None

    def health(self):
        now = time.monotonic()
        return {
            "running": bool(self.proc and self.proc.returncode is None),
            "responseAgeMs": int((now - self.last_response) * 1000)
            if self.last_response
            else None,
            "busyMs": int((now - self.started_rpc) * 1000) if self.started_rpc else 0,
        }

    async def exchange(self, line):
        async with asyncio.timeout(15):
            self.proc.stdin.write((line + "\n").encode())
            await self.proc.stdin.drain()
            while raw := await self.proc.stdout.readline():
                if raw.startswith((b'{"result":', b'{"error":')):
                    msg = json.loads(raw)
                    if "error" in msg:
                        raise ValueError(msg["error"])
                    result = msg["result"]
                    if line.startswith("render-rgba "):
                        size = self.meta["width"] * self.meta["height"] * 4
                        if type(result) is not int or result != size or size > 64 << 20:
                            raise RuntimeError("Invalid render length")
                        try:
                            result = await self.proc.stdout.readexactly(size)
                        except asyncio.IncompleteReadError as exc:
                            raise RuntimeError("Incomplete render") from exc
                    self.last_response = time.monotonic()
                    return result
        raise RuntimeError("Document worker exited")

    async def follow(self, events, rev, checkpoint=None):
        if not self.proc or self.proc.returncode is not None:
            await self.launch(
                checkpoint if checkpoint and checkpoint.revision <= rev else None
            )
        for e in events[self.cursor : rev]:
            if "structure" in e:
                await self.rpc(e["structure"])
                self.meta = await self.rpc("layers")
                self.layer_ids = e["afterLayers"]
                self.frame_ids = e["afterFrames"]
                self.index_links()
                actual = structure_digest(self.meta)
            else:
                actual = await self.rpc("paint " + encode(e).replace("\n", "|"))
            if actual != e["before"]:
                raise RuntimeError("Read replica diverged")
            self.cursor += 1


class Document(NativeWorker):
    def __init__(self, worker, path, state):
        self.path = Path(path).absolute()
        if (
            self.path.is_symlink()
            or not self.path.is_file()
            or self.path.suffix not in (".ase", ".aseprite")
        ):
            raise ValueError("Expected regular project file")
        self.worker = worker
        self.state = state
        state.mkdir(parents=True, exist_ok=True, mode=0o700)
        self.guard = (state / "lock").open("a")
        fcntl.flock(self.guard, fcntl.LOCK_EX | fcntl.LOCK_NB)
        self.lock = asyncio.Lock()
        self.clients = set()
        self.client_caps = {}
        self.client_ids = {}
        self.presence = {}
        self.presence_watchers = set()
        self.export_watchers = set()
        self.db = sqlite3.connect(state / "journal.db")
        self.db.execute("PRAGMA journal_mode=WAL")
        self.db.execute("PRAGMA synchronous=FULL")
        self.db.executescript("""
            CREATE TABLE IF NOT EXISTS original (id INTEGER PRIMARY KEY, source TEXT, bytes BLOB, generation TEXT);
            CREATE TABLE IF NOT EXISTS exports (id INTEGER PRIMARY KEY, revision INTEGER, hash TEXT, pending INTEGER);
            CREATE TABLE IF NOT EXISTS edits (rev INTEGER PRIMARY KEY, author TEXT, op TEXT, hash TEXT, data TEXT, UNIQUE(author,op));
        """)
        data = self.path.read_bytes()
        with self.db:
            created = self.db.execute(
                "INSERT OR IGNORE INTO original VALUES(1,?,?,?)",
                (str(self.path), data, secrets.token_hex(16)),
            )
            if created.rowcount:
                self.db.execute("INSERT INTO exports VALUES(1,0,?,0)", (digest(data),))
        source, self.initial, self.generation = self.db.execute(
            "SELECT source,bytes,generation FROM original"
        ).fetchone()
        if source != str(self.path):
            raise ValueError("Journal belongs to another document")
        self.first_structure = None
        self.raster_checkpoint = None
        self.restored = False
        self.history = []
        self.recover_export()
        super().__init__(worker, state, self.initial)
        self.reader = NativeWorker(worker, state / "reader", self.initial)
        self.read_lock = asyncio.Lock()

    async def shutdown(self):
        await self.reader.close()
        await self.close()
        with suppress(Exception):
            self.db.close()
        with suppress(Exception):
            self.guard.close()

    def recover_export(self, published=None):
        if published is None:
            data = self.path.read_bytes()
            current = digest(data)
        else:
            current, data = published
        row = self.db.execute(
            "SELECT revision FROM exports WHERE hash=? ORDER BY revision DESC LIMIT 1",
            (current,),
        ).fetchone()
        if not row:
            raise ValueError("File edited outside service. Reconcile before exporting")
        exported_at = self.path.stat().st_mtime
        with self.db:
            self.db.execute("UPDATE exports SET pending=0 WHERE hash=?", (current,))
            self.db.execute(
                "DELETE FROM exports WHERE pending=1 OR revision<?", (row[0],)
            )
        self.saved = row[0]
        self.disk_hash = current
        self.exported_at = exported_at
        # Readers can skip a saved raster prefix. Keep replaying all structural
        # commands because later undo can refer to the native command stack.
        if self.saved and (
            self.first_structure is None or self.saved < self.first_structure
        ):
            self.raster_checkpoint = RasterCheckpoint(self.saved, current, data)

    def pixel_key(self, frame, layer, x, y):
        target = self.layer_ids[layer]
        fid = self.frame_ids[frame]
        return (self.image_ids.get((target, fid), fid), target, x, y)

    def structure(self, user, r, revision, target=None, recovery=None):
        action = r["action"]
        if r["base"] != revision:
            raise ValueError("Refresh before changing structure")
        if recovery is not None:
            original = revision + 1
            body = encode(recovery).replace("\n", "|")
            command = f"S1 {original} recover -1 -1 -1 -1 -1 -1 {body}"
        elif target:
            original = target["source"]
            if any(e["author"] != user for e in self.history[target["revision"] :]):
                raise ValueError("Conflict with a later author's edit")
            if (
                self.layer_ids != target["afterLayers"]
                or self.frame_ids != target["afterFrames"]
            ):
                raise ValueError("Structure has changed")
            command = f"S1 {revision + 1} {action} {original} -1 -1 -1 -1 -1 "
        else:
            original = revision + 1
            op = r["kind"]
            if op not in (
                "add-layer",
                "add-group",
                "rename-layer",
                "delete-layer",
                "move-layer",
                "flags",
                "insert-frame",
                "delete-frame",
                "move-frame",
            ):
                raise ValueError("Invalid structural operation")

            def index(key):
                value = r.get(key, -1)
                if type(value) is not int:
                    raise ValueError("Invalid index")
                return require_int(value + 1, 65536) - 1

            def flag(key):
                if key not in r:
                    return -1
                if type(r[key]) is not bool:
                    raise ValueError("Invalid flag")
                return int(r[key])

            name = r.get("name", "")
            if (
                not isinstance(name, str)
                or len(name.encode()) > 255
                or any(ord(c) < 32 or ord(c) == 127 for c in name)
            ):
                raise ValueError("Invalid name")
            command = f"S1 {original} {op} {index('index')} {index('parent')} {index('after')} {flag('visible')} {flag('editable')} {flag('collapsed')} {name}"
        event = {
            "author": user,
            "op": r["id"],
            "action": action,
            "revision": revision + 1,
            "source": original,
            "structure": command,
            "beforeLayers": self.layer_ids.copy(),
            "beforeFrames": self.frame_ids.copy(),
            "pixels": [],
        }
        if target:
            event["afterLayers"] = target["beforeLayers"]
            event["afterFrames"] = target["beforeFrames"]
        return event

    async def apply_structure(self, event):
        if (
            self.layer_ids != event["beforeLayers"]
            or self.frame_ids != event["beforeFrames"]
        ):
            raise ValueError("Identity replay mismatch")
        permutation = await self.rpc(event["structure"])
        meta = await self.rpc("layers")
        if "afterLayers" not in event:
            revision = event["revision"]
            event["afterLayers"] = [
                self.layer_ids[i] if i >= 0 else f"layer-{revision}-{j}"
                for j, i in enumerate(permutation)
            ]
            frames = self.frame_ids.copy()
            _, _, op, index, _, after, *_ = event["structure"].split(maxsplit=6)
            if op == "script":
                frames.extend(
                    f"frame-{revision}-{i}"
                    for i in range(len(frames), meta["totalFrames"])
                )
            elif op == "insert-frame":
                frames.insert(int(index), f"frame-{revision}")
            elif op == "delete-frame":
                frames.pop(int(index))
            elif op == "move-frame":
                frames.insert(int(after), frames.pop(int(index)))
            event["afterFrames"] = frames
        if (
            len(event["afterLayers"]) != meta["layerCount"]
            or len(event["afterFrames"]) != meta["totalFrames"]
        ):
            raise ValueError("Unexpected topology")
        self.layer_ids = event["afterLayers"]
        self.frame_ids = event["afterFrames"]
        self.meta = meta
        self.index_links()
        self.structure_revision = event["revision"]
        return structure_digest(meta)

    async def apply(self, edit):
        if "structure" in edit:
            return await self.apply_structure(edit)
        return await self.rpc("paint " + encode(edit).replace("\n", "|"))

    def record(self, event):
        previous = self.history[-1]["chain"] if self.history else self.initial_hash
        event["chain"] = digest(
            (previous + "\n" + (event.get("structure") or encode(event))).encode()
        )
        self.history.append(event)
        if "structure" in event and self.first_structure is None:
            self.first_structure = event["revision"]
            # On cold start the export was loaded before examining the journal.
            if (
                self.raster_checkpoint
                and self.raster_checkpoint.revision >= self.first_structure
            ):
                self.raster_checkpoint = None
        for layer, x, y, _ in event["pixels"]:
            key = self.pixel_key(event["frame"], layer, x, y)
            self.touched[key] = event["revision"]
            self.writers[key][event["author"]] = event["revision"]
        author = event["author"]
        if event["action"] == "discard":
            while (
                self.undo[author]
                and self.undo[author][-1]["revision"] > event["discardAfter"]
            ):
                self.undo[author].pop()
            self.redo[author].clear()
        elif event["action"] == "undo":
            self.undo[author].pop()
            self.redo[author].append(event)
        else:
            if event["action"] == "redo":
                self.redo[author].pop()
            else:
                self.redo[author].clear()
            self.undo[author].append(event)

    async def start(self):
        self.restored = False
        await self.close()
        try:
            await self.restore()
            self.restored = True
        except BaseException:
            await self.close()
            raise

    async def restore(self):
        await self.launch()
        self.writers = defaultdict(dict)
        self.history = []
        self.touched = {}
        self.undo, self.redo = defaultdict(list), defaultdict(list)
        for (raw,) in self.db.execute("SELECT data FROM edits ORDER BY rev"):
            event = json.loads(raw)
            if await self.apply(event) != event["before"]:
                raise RuntimeError("Journal replay mismatch")
            if "structure" not in event and "frameId" not in event:
                event["frameId"] = self.frame_ids[event["frame"]]
                event["layerIds"] = {
                    str(p[0]): self.layer_ids[p[0]] for p in event["pixels"]
                }
            self.record(event)

    def source_stamp(self):
        info = self.path.lstat()
        return (
            info.st_dev,
            info.st_ino,
            info.st_size,
            info.st_mtime_ns,
            info.st_ctime_ns,
        )

    def check_source(self):
        stamp = self.source_stamp()
        if self.path.is_symlink() or digest(self.path.read_bytes()) != self.disk_hash:
            raise ValueError("External edit detected")
        return stamp

    def stage_export(self, output, tmp):
        data = output.read_bytes()
        if (
            len(data) < 128
            or data[4:6] != b"\xe0\xa5"
            or int.from_bytes(data[:4], "little") != len(data)
        ):
            raise ValueError("Invalid checkpoint")
        tmp.write(data)
        tmp.flush()
        os.fchmod(tmp.fileno(), self.path.stat().st_mode & 0o777)
        os.fsync(tmp.fileno())
        return digest(data), data

    def sync_export(self):
        fd = os.open(self.path.parent, os.O_DIRECTORY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)
        return digest(self.path.read_bytes())

    async def publish(self, revision, output, authorized):
        # File I/O can stall independently of the native serializer. Keep
        # SQLite and publication of the new revision on the event loop.
        tmp = None
        try:
            with tempfile.NamedTemporaryFile(dir=self.path.parent, delete=False) as tmp:
                new_hash, data = await asyncio.to_thread(self.stage_export, output, tmp)
            stamp = await asyncio.to_thread(self.check_source)
            if authorized and not await authorized():
                raise ValueError("Access revoked")
            with self.db:
                self.db.execute(
                    "INSERT INTO exports(revision,hash,pending) VALUES (?,?,1)",
                    (revision, new_hash),
                )
            # Recheck after yielding for the digest and syncing the intent.
            if self.source_stamp() != stamp:
                raise ValueError("External edit detected")
            os.replace(tmp.name, self.path)
            published = await asyncio.to_thread(self.sync_export)
            if published != new_hash:
                raise ValueError("External edit detected")
            self.recover_export((published, data))
            # New edits may already have committed beyond this checkpoint.
            self.broadcast(
                {"type": "exported", "saved": self.saved}, self.export_watchers
            )
        finally:
            if tmp is not None:
                Path(tmp.name).unlink(missing_ok=True)

    async def discard(self, user, r, key, authorized=None):
        """Compensate only this author's unsaved strokes, as one journal transaction."""
        rev = len(self.history)
        if self.read_lock.locked():
            raise ValueError("Wait for the current export or read to finish")
        if (
            require_int(r["expectedRevision"], rev) != rev
            or require_int(r["expectedSaved"], rev) != self.saved
        ):
            raise ValueError("Document changed. Review before discarding")
        # Snapshot under the writer lock. A save cannot capture a partial
        # discard, and a peer cannot change the checked pixels mid-operation.
        pending = []
        for event in reversed(self.history[self.saved :]):
            if event["author"] != user:
                continue
            if event["action"] == "discard":
                break
            pending.append(event)
        if not pending:
            return {"revision": rev, "saved": self.saved}
        if self.structure_revision >= pending[-1]["revision"]:
            raise ValueError("Cannot discard across layer or frame changes")
        seen = set()
        batches = []
        # Keep the first preimage of each cell, including linked cels.
        # Pack long drawing sessions into a few ordinary replica commits.
        for event in reversed(pending):
            frame = event["frame"]
            for point in event["before"]:
                layer, x, y, _ = point
                cell = self.pixel_key(frame, layer, x, y)
                if cell in seen:
                    continue
                if any(
                    writer != user and number > event["revision"]
                    for writer, number in self.writers[cell].items()
                ):
                    raise ValueError("Another author changed a draft pixel")
                seen.add(cell)
                if (
                    not batches
                    or frame != batches[-1][0]
                    or len(batches[-1][1]) >= 16384
                    or len(batches[-1][2]) >= 64
                ):
                    batches.append((frame, [], {}))
                batches[-1][1].append(point)
                batches[-1][2][str(layer)] = event["layerIds"][str(layer)]
        changes = []
        try:
            for offset, (frame, pixels, layers) in enumerate(batches, 1):
                inverse = {
                    "action": "discard",
                    "author": user,
                    "op": r["id"] if offset == len(batches) else secrets.token_hex(24),
                    "frame": frame,
                    "frameId": self.frame_ids[frame],
                    "layerIds": layers,
                    "native": True,
                    "pixels": pixels,
                    "revision": rev + offset,
                    "discardAfter": self.saved,
                }
                inverse["before"] = await self.apply(inverse)
                changes.append(inverse)
            if authorized and not await authorized():
                raise ValueError("Access revoked")
            with self.db:
                self.db.executemany(
                    "INSERT INTO edits VALUES(?,?,?,?,?)",
                    [
                        (e["revision"], user, e["op"], key, json.dumps(e))
                        for e in changes
                    ],
                )
            for change in changes:
                self.record(change)
        except BaseException:
            await self.close()
            raise
        for index, change in enumerate(changes):
            if index and index % 16 == 0:
                await asyncio.sleep(0)
            self.broadcast(self.change(change))
        return {"revision": len(self.history), "saved": self.saved}

    def prepare(self, user, r):
        action = r["action"]
        revision = len(self.history)
        base = require_int(r["base"], revision)
        if "expectedRevision" in r and (
            type(r["expectedRevision"]) is not int or r["expectedRevision"] != revision
        ):
            raise ValueError("Stale revision")
        dependencies = set()
        if "dependencies" in r:
            receipts = r["dependencies"]
            if (
                action != "paint"
                or r.get("native") is not True
                or "expectedRevision" in r
                or not isinstance(receipts, list)
                or len(receipts) > 64
            ):
                raise ValueError("Invalid stroke dependencies")
            previous = base
            for receipt in receipts:
                if not isinstance(receipt, list) or len(receipt) != 2:
                    raise ValueError("Invalid stroke dependency")
                number = require_int(receipt[0], revision)
                if number <= previous:
                    raise ValueError("Unordered stroke dependency")
                event = self.history[number - 1]
                # The predecessor already passed overlap checks back to its
                # own base. A newer base could hide an intervening write.
                if (
                    event["author"] != user
                    or event["op"] != receipt[1]
                    or event["action"] != "paint"
                    or not event["native"]
                    or event.get("base", number) > base
                ):
                    raise ValueError("Unverified stroke dependency")
                dependencies.add(number)
                previous = number
        recovering = action == "recover"
        if recovering:
            action = r.get("direction")
            if action not in ("undo", "redo") or "expectedRevision" not in r:
                raise ValueError("Recovery requires a direction and revision")
        if action in ("undo", "redo"):
            stack = (self.undo if action == "undo" else self.redo)[user]
            if not stack:
                raise ValueError("No eligible operation")
            target = stack[-1]
            if base != revision:
                raise ValueError("Refresh before undo or redo")
            if "structure" in target:
                if recovering:
                    raise ValueError("Only pixel conflicts can be recovered")
                return self.structure(user, r, revision, target)
            # Lua and imports can replace whole images. Their
            # inverse is structural and has no per-pixel writer records.
            if any(
                e["author"] != user
                and "structure" in e
                and self.history[e["source"] - 1]["action"] in ("lua", "import-layer")
                for e in self.history[target["revision"] :]
            ):
                raise ValueError("Conflict with another author's image transaction")
            indices = {layer: i for i, layer in enumerate(self.layer_ids)}
            if target["frameId"] not in self.frame_ids or not set(
                target["layerIds"].values()
            ).issubset(indices):
                raise ValueError("The original frame or layer no longer exists")
            frame = self.frame_ids.index(target["frameId"])
            pixels = [
                [indices[target["layerIds"][str(layer)]], x, y, color]
                for layer, x, y, color in target["before"]
            ]
            native = True
            base = target["revision"]
        elif action == "structure":
            return self.structure(user, r, revision)
        elif action in ("paint", "recover-stroke"):
            if action == "recover-stroke":
                if "expectedRevision" not in r or r.get("native") is not True:
                    raise ValueError(
                        "Stroke recovery requires native pixels and revision"
                    )
                if require_int(r["draftBase"], revision) < self.structure_revision:
                    raise ValueError("Structure changed since the draft")
            if base < self.structure_revision:
                raise ValueError("Structure changed. Refresh the target")
            frame = require_int(r["frame"], self.meta["totalFrames"] - 1)
            pixels, native = r["pixels"], r.get("native") is True
        else:
            raise ValueError("Unsupported action")
        if not isinstance(pixels, list) or not 1 <= len(pixels) <= 32768:
            raise ValueError("Invalid patch size")
        seen = set()
        conflicts = []
        for point in pixels:
            if not isinstance(point, list) or len(point) != 4:
                raise ValueError("Bad pixel")
            layer, x, y, color = point
            require_int(layer, self.meta["layerCount"] - 1)
            require_int(x, self.meta["width"] - 1)
            require_int(y, self.meta["height"] - 1)
            if isinstance(color, dict):
                if native or set(color) != {"paletteIndex"} or not self.meta["indexed"]:
                    raise ValueError("paletteIndex requires a non-native indexed edit")
                require_int(color["paletteIndex"], 255)
            else:
                require_int(color, 0xFFFFFFFF)
            key = self.pixel_key(frame, layer, x, y)
            if key in seen:
                raise ValueError("Duplicate pixel")
            seen.add(key)
            last = self.touched.get(key, 0)
            # A later stroke by the same author may already have been undone.
            # Never step through another author's changes, even on ABA.
            if (
                action in ("undo", "redo")
                and last > base
                and all(
                    author == user or touched <= base
                    for author, touched in self.writers[key].items()
                )
            ):
                continue
            if last > base and last not in dependencies:
                if recovering:
                    # Only the author's journal preimage supplies pixels. Never
                    # trust replacement values or a target layer from the client.
                    return self.structure(
                        user,
                        r,
                        revision,
                        recovery={"pixels": pixels, "frame": frame, "native": True},
                    )
                conflicts.append((layer, y, x))
        if conflicts:
            error = UndoConflict if action in ("undo", "redo") else PixelConflict
            raise error(revision, frame, conflicts)
        if action == "recover-stroke":
            # A draft is an explicit edit on a new hidden copy. It cannot
            # substitute for journal preimages used by undo/redo recovery.
            return self.structure(
                user,
                r,
                revision,
                recovery={"pixels": pixels, "frame": frame, "native": True},
            )
        if recovering:
            raise ValueError("No conflicting pixels to recover")
        return {
            "action": action,
            "author": user,
            "frame": frame,
            "pixels": pixels,
            "frameId": self.frame_ids[frame],
            "layerIds": {str(p[0]): self.layer_ids[p[0]] for p in pixels},
            "native": native,
            "base": base,
            "revision": revision + 1,
            "op": r["id"],
        }

    def change(self, e):
        return {
            "type": "commit",
            "revision": e["revision"],
            "op": e["op"],
            "body": e.get("structure") or encode(e),
            "chain": e["chain"],
        }

    async def read(self, worker, meta, rev, user, r, authorized=None):
        action = r["action"]
        if action == "inspect":
            query = r["query"]
            if not isinstance(query, dict):
                raise ValueError("Invalid query")
            scope = digest(user.encode())
            result = await worker.rpc(
                "inspect " + scope + " " + json.dumps(query, allow_nan=False)
            )
            return {
                "revision": rev,
                "data": result["data"],
                "rawBase64": base64.b64encode(bytes.fromhex(result["bytes"])).decode(),
            }
        if action == "render":
            frame = require_int(r.get("frame", 0), meta["totalFrames"] - 1)
            # Save replies, spectators and explicit captures often request
            # the same composite. Only reuse it after validating this read.
            key = (rev, frame)
            if worker.last_render and worker.last_render[0] == key:
                encoded = worker.last_render[1]
            else:
                rgba = await worker.rpc(f"render-rgba {frame}")
                encoded = await asyncio.to_thread(
                    png, meta["width"], meta["height"], rgba
                )
                worker.last_render = (key, encoded) if len(encoded) <= 8 << 20 else None
            return {"revision": rev, "png": encoded}
        if action == "save":
            await asyncio.to_thread(self.check_source)
            if rev != self.saved:
                await worker.rpc("save")
                # Don't release the reader or reuse its output while an
                # outstanding thread still owns the checkpoint.
                publication = asyncio.create_task(
                    self.publish(rev, worker.output, authorized)
                )
                try:
                    await asyncio.shield(publication)
                except asyncio.CancelledError:
                    await publication
                    raise
            return {"revision": rev, "saved": self.saved}
        if action == "export-sheet":
            opts = {}
            for key in ("sheetType", "format"):
                if key in r:
                    if not isinstance(r[key], str) or len(r[key]) > 32:
                        raise ValueError(f"Invalid {key}")
                    opts[key] = r[key]
            for key in (
                "trim",
                "ignoreEmpty",
                "listLayers",
                "listTags",
                "listSlices",
                "splitLayers",
                "splitTags",
            ):
                if key in r:
                    if type(r[key]) is not bool:
                        raise ValueError(f"Invalid {key}")
                    opts[key] = r[key]
            for key in ("borderPadding", "shapePadding", "innerPadding"):
                if key in r:
                    opts[key] = require_int(r[key], 256)
            if "scale" in r:
                sc = r["scale"]
                if not isinstance(sc, (int, float)) or isinstance(sc, bool) or not 0.25 <= float(sc) <= 16.0:
                    raise ValueError("Invalid scale")
                opts["scale"] = float(sc)
            exported = await worker.rpc(
                "export-sheet " + json.dumps(opts, separators=(",", ":"))
            )
            return dict(exported, revision=rev)
        if action == "export":
            fmt = r.get("format")
            if fmt not in ("psd", "svg", "css", "aseprite", "tileset-png"):
                raise ValueError(
                    "Unsupported export format (expected psd, svg, css, aseprite, or tileset-png)"
                )
            layer_idx = r.get("layer", -1)
            if type(layer_idx) is not int or not -1 <= layer_idx <= 65535:
                raise ValueError("Invalid layer index for export")
            exported = await worker.rpc(f"export {fmt} {layer_idx}")
            return dict(exported, revision=rev)
        raise ValueError("Unsupported read action")

    async def query(self, user, rights, r, authorized):
        # Take an immutable prefix under the writer lock, then let writes
        # continue while a single ordered reader renders or exports that prefix.
        async with self.read_lock:
            async with self.lock:
                if not await authorized():
                    raise ValueError("Access revoked")
                if not self.proc or self.proc.returncode is not None:
                    await self.start()
                rev = len(self.history)
                self.validate_read(r, rights, rev)
                meta = self.meta
                # The captured list is append-only. A restart allocates a new one.
                history = self.history
            try:
                await self.reader.follow(history, rev, self.raster_checkpoint)
                if not await authorized():
                    raise ValueError("Access revoked")
                return await self.read(self.reader, meta, rev, user, r, authorized)
            except BaseException:
                await self.reader.close()
                raise

    def validate_read(self, r, rights, rev):
        if r.get("generation") != self.generation:
            raise ValueError("Wrong generation")
        if r["action"] in ("save", "export", "export-sheet") and "export" not in rights:
            raise ValueError("Export denied")
        if (
            "draftBase" in r
            and require_int(r["draftBase"], rev) < self.structure_revision
        ):
            raise ValueError("Structure changed since the draft")
        if require_int(r.get("expectedRevision", rev), 2**53 - 1) != rev:
            raise ValueError("Stale revision")
        if require_int(r.get("minimumRevision", 0), 2**53 - 1) > rev:
            raise ValueError("Minimum revision unavailable")

    async def import_layer(self, user, r, authorized):
        rev = len(self.history)
        if (
            require_int(r["base"], 2**53 - 1) != rev
            or require_int(r["expectedRevision"], 2**53 - 1) != rev
        ):
            raise ValueError("Stale import revision")
        frame = require_int(r.get("frame", 0), self.meta["totalFrames"] - 1)
        width, height = self.meta["width"], self.meta["height"]
        w, h = require_int(r["width"], 65535), require_int(r["height"], 65535)
        if not w or not h or max(w * h, width * height) > 4194304:
            raise ValueError("Import and canvas must each be at most 4 Mi pixels")
        x, y = r.get("x", 0), r.get("y", 0)
        if any(type(v) is not int or not -32768 <= v <= 32767 for v in (x, y)):
            raise ValueError("Invalid import position")
        mode = r.get("mode", "replace")
        create = r.get("createLayer", False)
        if mode not in ("replace", "overlay") or type(create) is not bool:
            raise ValueError("Invalid import mode")
        if "visible" in r and type(r["visible"]) is not bool:
            raise ValueError("Invalid layer visibility")
        visible = int(r.get("visible", -1))
        opacity = require_int(r["opacity"], 255) if "opacity" in r else -1
        payload = r["zrgba"]
        if not isinstance(payload, str) or not re.fullmatch(
            r"[A-Za-z0-9+/]+={0,2}", payload
        ):
            raise ValueError("Expected a base64 compressed RGBA plane")
        prefix = ""
        count = self.meta["layerCount"]
        if create:
            if "layer" in r or "layerPath" in r:
                raise ValueError("Choose a new or existing layer")
            name = r["layerName"]
            if (
                not isinstance(name, str)
                or not 1 <= len(name.encode()) <= 255
                or any(ord(c) < 32 or ord(c) == 127 for c in name)
            ):
                raise ValueError("Invalid import layer name")
            layer = count
            prefix = f"L -1 {name.encode().hex()} "
        else:
            if ("layer" in r) == ("layerPath" in r) or "layerName" in r:
                raise ValueError("Specify layer or layerPath for an existing layer")
            if "layer" in r:
                layer = require_int(r["layer"], count - 1)
            else:
                matches = [
                    l["index"]
                    for l in self.meta["layers"]
                    if l["path"] == r["layerPath"]
                ]
                if len(matches) != 1:
                    raise ValueError("Missing or ambiguous layer path")
                layer = matches[0]
            entry = next(l for l in self.meta["layers"] if l["index"] == layer)
            name = entry["name"]
            if (
                entry["kind"] != "image"
                or entry["background"]
                or not entry["effectiveEditable"]
            ):
                raise ValueError("Choose an editable non-background image layer")
        plan = f"{prefix}I {layer} {frame} {x} {y} {w} {h} {int(mode == 'overlay')} {visible} {opacity} {payload}"
        before = await self.rpc(f"render-rgba {frame}")
        if authorized and not await authorized():
            raise ValueError("Access revoked")
        return self.image_event(user, r, plan), {
            "layer": layer,
            "layerName": name,
            "frame": frame,
            "width": width,
            "height": height,
            "baseRevision": rev,
            "before": base64.b64encode(before).decode(),
        }

    async def script(self, user, r, rights, authorized):
        rev = len(self.history)
        if "script" not in rights:
            raise ValueError("Lua requires script permission")
        if r.get("base") != rev or require_int(r["expectedRevision"], 2**53 - 1) != rev:
            raise ValueError("Stale Lua revision")
        source = r["source"]
        params = r.get("params", {})
        if (
            not isinstance(source, str)
            or not 0 < len(source.encode()) <= 65536
            or not isinstance(params, dict)
            or len(json.dumps(params)) > 16384
            or not all(
                isinstance(k, str) and isinstance(v, str) for k, v in params.items()
            )
        ):
            raise ValueError("Invalid Lua source or params")
        frame = require_int(r.get("frame", 0), self.meta["totalFrames"] - 1)
        layer = require_int(r.get("layer", 0), self.meta["layerCount"] - 1)
        width, height = self.meta["width"], self.meta["height"]
        if width * height > 4194304:
            raise ValueError("Lua requires a canvas of at most 4 Mi pixels")
        payload = json.dumps(
            {
                "source": source,
                "params": params,
                "frame": frame,
                "layer": layer,
                "name": self.path.name,
            },
            allow_nan=False,
        )
        reply = await self.rpc("luau " + payload)
        plan = reply.get("plan", "")
        if not isinstance(plan, str) or len(plan) > 1900000 or not re.fullmatch(r"[A-Za-z0-9 -]*", plan):
            raise ValueError("Luau command stream invalid or exceeds 1.9 MB")
        save_requested = reply.get("saveRequested") is True
        if save_requested and "export" not in rights:
            raise ValueError("Export denied")
        exports = [
            png(int(w), int(h), bytes.fromhex(raw))
            for w, h, raw in reply.get("exports", [])
        ]
        before = await self.rpc(f"render-rgba {frame}")
        if authorized and not await authorized():
            raise ValueError("Access revoked")
        result = {
            "stdout": str(reply.get("stdout", "")),
            "saveRequested": save_requested,
            "exports": exports,
            "width": width,
            "height": height,
            "frame": frame,
            "before": base64.b64encode(before).decode(),
            "baseRevision": rev,
        }
        if not plan:
            return None, result
        return self.image_event(user, r, plan), result

    def image_event(self, user, r, plan):
        rev = len(self.history)
        return {
            "author": user,
            "op": r["id"],
            "action": r["action"],
            "revision": rev + 1,
            "source": rev + 1,
            "structure": f"S1 {rev + 1} script -1 -1 -1 -1 -1 -1 {plan}",
            "beforeLayers": self.layer_ids.copy(),
            "beforeFrames": self.frame_ids.copy(),
            "pixels": [],
        }

    async def request(self, user, rights, r, authorized=None):
        rev = len(self.history)
        action = r["action"]
        if action == "join":
            resume = r.get("resume")
            cursor = 0
            source = self.initial
            source_hash = self.initial_hash
            if resume is not None:
                if resume["generation"] != self.generation:
                    raise ValueError("Document replaced")
                cursor = require_int(resume["revision"], rev)
                if r.get("verified") and resume.get("chain") != (
                    self.history[cursor - 1]["chain"] if cursor else self.initial_hash
                ):
                    raise ValueError("Invalid resume digest")
            elif r.get("headless"):
                cursor = rev
            elif r.get("verified") and self.raster_checkpoint:
                cursor, source_hash, source = self.raster_checkpoint
            snapshot = b"" if resume or r.get("headless") else source
            changes = [self.change(e) for e in self.history[cursor:]]
            req_caps_set = {
                cap for e in self.history[cursor:] for cap in event_capabilities(e)
            }
            if self.meta.get("slices"):
                req_caps_set.add("slices-v1")
            if self.meta.get("tilesets"):
                req_caps_set.add("tilemaps-v1")
            req_caps = sorted(req_caps_set)
            client_caps = r.get("capabilities")
            if client_caps is not None:
                if not isinstance(client_caps, list) or not all(
                    isinstance(c, str) for c in client_caps
                ):
                    raise ValueError("Invalid client capabilities")
                missing = sorted(set(req_caps) - set(client_caps))
                if missing:
                    raise ValueError(
                        "Client missing required document capabilities: "
                        + ", ".join(missing)
                    )
            return {
                "snapshotRevision": cursor,
                "snapshotHash": source_hash,
                "chain": self.history[cursor - 1]["chain"]
                if cursor
                else self.initial_hash,
                "head": self.history[-1]["chain"] if rev else self.initial_hash,
                "generation": self.generation,
                "revision": rev,
                "saved": self.saved,
                "capabilities": list(SERVER_CAPABILITIES),
                "requiredCapabilities": req_caps,
                "meta": self.meta,
                "bytes": snapshot
                if r.get("binary")
                else base64.b64encode(snapshot).decode(),
                "changes": changes,
            }
        if r.get("generation") != self.generation:
            raise ValueError("Wrong generation")
        if action == "history":
            # Ordinary joins may skip a raster prefix. Replay needs the
            # original ASE and every operation, including structural undo.
            end = require_int(r["end"], rev)
            cursor = require_int(r["cursor"], end)
            result = {"revision": end, "changes": []}
            if cursor == 0:
                result["checkpoint"] = base64.b64encode(self.initial).decode()
            size = 0
            for event in self.history[cursor : min(end, cursor + 256)]:
                commit = self.change(event)
                result["changes"].append(commit)
                size += len(commit["body"])
                if size >= 2 << 20:
                    break
            return result
        if action == "receipt":
            row = self.db.execute(
                "SELECT rev FROM edits WHERE author=? AND op=?", (user, r["op"])
            ).fetchone()
            return {"revision": row[0] if row else rev, "duplicate": bool(row)}
        if action == "status":
            return {
                "revision": rev,
                "saved": self.saved,
                "pending": rev - self.saved,
                "generation": self.generation,
                "head": self.history[-1]["chain"] if rev else self.initial_hash,
                "exportHash": self.disk_hash,
                "exportAgeMs": max(0, int((time.time() - self.exported_at) * 1000)),
                "writer": self.health(),
                "reader": self.reader.health(),
                "readerRevision": self.reader.cursor,
            }
        if action in ("render", "inspect", "layers", "save"):
            self.validate_read(r, rights, rev)
            if action != "layers":
                return await self.read(self, self.meta, rev, user, r)
        if action == "layers":
            self.meta = await self.rpc("layers")
            self.index_links()
            return {"revision": rev, "data": self.meta}
        if "edit" not in rights:
            raise ValueError("Edit denied")
        key = digest(json.dumps(r, sort_keys=True).encode())
        row = self.db.execute(
            "SELECT rev,hash FROM edits WHERE author=? AND op=?", (user, r["id"])
        ).fetchone()
        if row:
            if row[1] != key:
                raise ValueError("Operation ID reused")
            return {"revision": row[0], "duplicate": True}
        if action == "discard":
            return await self.discard(user, r, key, authorized)
        result = {}
        if action == "import-layer":
            event, result = await self.import_layer(user, r, authorized)
        elif action == "lua":
            event, result = await self.script(user, r, rights, authorized)
            if not event:
                return dict(result, after=result["before"], revision=rev)
        else:
            event = self.prepare(user, r)
        try:
            event["before"] = await self.apply(event)
            if action in ("lua", "import-layer"):
                result["after"] = base64.b64encode(
                    await self.rpc(f"render-rgba {result['frame']}")
                ).decode()
            if authorized and not await authorized():
                raise ValueError("Access revoked")
            with self.db:
                self.db.execute(
                    "INSERT INTO edits VALUES(?,?,?,?,?)",
                    (rev + 1, user, r["id"], key, json.dumps(event)),
                )
            self.record(event)
        except BaseException:
            # No other request can observe the staged transaction.
            await self.close()
            raise
        req_caps = event_capabilities(event)
        if req_caps:
            self.broadcast(self.change(event), required=req_caps)
        else:
            self.broadcast(self.change(event))
        return dict(result, revision=rev + 1)

    def broadcast(self, event, subscribers=None, required=()):
        req_set = set(required)
        client_caps = getattr(self, "client_caps", {}) if req_set else None
        for queue in self.clients if subscribers is None else subscribers:
            caps = client_caps.get(queue) if client_caps else None
            if req_set and caps is not None and not req_set.issubset(caps):
                missing = sorted(req_set - caps)
                while not queue.empty():
                    queue.get_nowait()
                queue.put_nowait(("upgrade", missing))
                continue
            if queue.full():
                while not queue.empty():
                    queue.get_nowait()
                queue.put_nowait(None)
            else:
                queue.put_nowait(event)

    def broadcast_ephemeral(self, event, exclude=None):
        """Best-effort broadcast to presence subscribers; never triggers a 1013 resync."""
        for queue in self.presence_watchers:
            if queue is exclude or queue.qsize() >= 32:
                continue
            with suppress(asyncio.QueueFull):
                queue.put_nowait(event)

    def update_presence(self, client_id, actor, payload):
        entry = dict(self.presence.get(client_id, {"clientId": client_id, "actor": actor}))
        entry["actor"] = actor
        if "layer" in payload:
            layer = payload["layer"]
            entry["layer"] = None if layer is None else require_int(layer, 65535)
        if "frame" in payload:
            frame = payload["frame"]
            entry["frame"] = None if frame is None else require_int(frame, 65535)
        if "cursor" in payload:
            cur = payload["cursor"]
            if cur is None:
                entry["cursor"] = None
            elif (
                isinstance(cur, list)
                and len(cur) == 2
                and all(type(n) is int and -65535 <= n <= 65535 for n in cur)
            ):
                entry["cursor"] = cur
            else:
                raise ValueError("Invalid presence cursor")
        if "tool" in payload:
            tool = payload["tool"]
            if tool is None:
                entry["tool"] = None
            elif (
                isinstance(tool, str)
                and 1 <= len(tool) <= 32
                and all(32 <= ord(c) < 127 for c in tool)
            ):
                entry["tool"] = tool
            else:
                raise ValueError("Invalid presence tool")
        entry["updatedAt"] = int(time.time() * 1000)
        self.presence[client_id] = entry
        return list(self.presence.values())


def static_routes(config):
    files = {}
    sockets = []
    for origin in config["origins"]:
        u = urlsplit(origin)
        if (
            u.scheme not in ("http", "https")
            or not u.hostname
            or u.path
            or u.query
            or u.fragment
            or u.username
            or any(c in origin for c in ";' \r\n")
        ):
            raise ValueError("Invalid workshop origin")
        sockets.append(("wss://" if u.scheme == "https" else "ws://") + u.netloc)
    if config.get("managedLocal"):
        sockets.append("ws://127.0.0.1:*")
    if "bundle" in config:
        bundle = Path(config["bundle"])
        files["/"] = ("text/html", Path(__file__).with_name("workshop.html"))
        if config.get("managedLocal"):
            files["/local"] = files["/"]
        files["/bridge.js"] = ("text/javascript", Path(config["bridge"]))
        for ext, kind in (
            ("js", "text/javascript"),
            ("html", "text/html"),
            ("data", "application/octet-stream"),
            ("wasm", "application/wasm"),
        ):
            files["/besprited." + ext] = (kind, bundle / ("besprited." + ext))

    async def process(path, headers):
        if config.get("managedLocal"):
            if headers.get("Host") != urlsplit(config["origins"][0]).netloc:
                return HTTPStatus.FORBIDDEN, [], b""
            if any(
                not re.fullmatch(r"http://127[.]0[.]0[.]1:[0-9]{1,5}", origin)
                for origin in headers.get_all("Origin")
            ):
                return HTTPStatus.FORBIDDEN, [], b""
        if headers.get("Upgrade", "").lower() == "websocket":
            return None
        if path.startswith("/besprited.html?"):
            path = "/besprited.html"
        if path not in files:
            return HTTPStatus.NOT_FOUND, [], b""
        kind, file = files[path]
        return (
            HTTPStatus.OK,
            [
                ("Content-Type", kind),
                ("Cross-Origin-Opener-Policy", "same-origin"),
                ("Cross-Origin-Embedder-Policy", "require-corp"),
                ("Cross-Origin-Resource-Policy", "same-origin"),
                ("Cache-Control", "private, no-store"),
                ("Referrer-Policy", "no-referrer"),
                ("X-Content-Type-Options", "nosniff"),
                (
                    "Content-Security-Policy",
                    f"default-src 'self'; connect-src 'self' {' '.join(sockets)}; script-src 'self' 'unsafe-inline' 'wasm-unsafe-eval' blob:; style-src 'unsafe-inline'; worker-src 'self' blob:; img-src 'self' data: blob:; frame-ancestors 'self'; base-uri 'none'; form-action 'none'",
                ),
            ],
            await asyncio.to_thread(file.read_bytes),
        )

    return process


class Access:
    """The manifest is fixed while running. Principal changes take effect live."""

    def __init__(self, config, path):
        self.config = config
        self.path = path
        self.stamp = None

    def lookup(self, credential, document):
        if self.path:
            try:
                info = self.path.stat()
                stamp = (info.st_ino, info.st_mtime_ns, info.st_ctime_ns, info.st_size)
                if stamp != self.stamp:
                    new = json.loads(self.path.read_text())
                    if new["documents"] != self.config["documents"] or not isinstance(
                        new["principals"], dict
                    ):
                        return None
                    self.config["principals"] = new["principals"]
                    self.stamp = stamp
            except (OSError, ValueError, TypeError, KeyError):
                return None
        actor = self.config["principals"].get(credential)
        if not isinstance(actor, dict) or not isinstance(actor.get("access"), dict):
            return None
        name = actor.get("name")
        expiry = actor.get("expires", float("inf"))
        if (
            not isinstance(name, str)
            or not name
            or not isinstance(expiry, (float, int))
            or not time.time() < expiry
        ):
            return None
        rights = actor["access"].get(document)
        if not isinstance(rights, list) or "read" not in rights:
            return None
        return name, rights


async def run(
    config, worker, state, port, config_path=None, *, listener=None, ready=None
):
    access = Access(config, config_path)
    files = [Path(path).resolve() for path in config["documents"].values()]
    if len(files) != len(set(files)):
        raise ValueError("Duplicate document file")
    for key in config["documents"]:
        if not key:
            raise ValueError("Empty document ID")
    docs = {
        key: Document(worker, path, state / digest(key.encode()))
        for key, path in config["documents"].items()
    }

    probe_seconds = config.get("probeSeconds", 5)

    async def probe(doc):
        while True:
            await asyncio.sleep(probe_seconds)
            if not doc.clients or doc.lock.locked() or not doc.proc:
                continue
            async with doc.lock:
                if doc.proc and doc.proc.returncode is None:
                    try:
                        async with asyncio.timeout(3):
                            await doc.rpc("ping")
                    except (OSError, RuntimeError, TimeoutError, ValueError):
                        await doc.close()

    async def client(ws):
        queue = asyncio.Queue(64)

        async def sender():
            while True:
                try:
                    item = await asyncio.wait_for(queue.get(), 1)
                except TimeoutError:
                    item = False
                if not await authorized():
                    return
                if item is None:
                    await ws.close(1013, "Resync required")
                    return
                if isinstance(item, tuple) and item[0] == "upgrade":
                    await ws.close(1008, "Upgrade required: " + ",".join(item[1]))
                    return
                if item:
                    # Binary joins transfer the checkpoint on the authenticated
                    # channel without base64, a second URL or a race with edits.
                    if isinstance(item.get("bytes"), bytes):
                        checkpoint = item.pop("bytes")
                        header = json.dumps(item, separators=(",", ":")).encode()
                        await ws.send(
                            [struct.pack(">I", len(header)), header, checkpoint]
                        )
                    else:
                        await ws.send(json.dumps(item, separators=(",", ":")))

        doc = None
        task = None
        try:
            first = json.loads(await asyncio.wait_for(ws.recv(), 10))
            if not isinstance(first, dict) or not isinstance(first.get("token"), str):
                await ws.close(1008, "Access denied")
                return
            token = first["token"]
            name = first["document"]
            credential = digest(token.encode())
            actor = (
                access.lookup(credential, name)
                if isinstance(name, str) and len(token) >= 32
                else None
            )
            if not actor or name not in docs or first.get("version") != 1:
                await ws.close(1008, "Access denied")
                return
            user, rights = actor
            expires = time.monotonic() + config.get("sessionSeconds", 900)

            async def authorized():
                if access.lookup(credential, name) != actor:
                    await ws.close(1008, "Access revoked")
                    return False
                if time.monotonic() >= expires:
                    await ws.close(1012, "Renew session")
                    return False
                return True

            doc = docs[name]
            task = asyncio.create_task(sender())
            window = time.monotonic()
            requests = 0
            client_id = secrets.token_hex(8)
            raw_caps = first.get("capabilities")
            with request_trace(first, name, "join", doc) as finish:
                async with doc.lock:
                    if not doc.proc or doc.proc.returncode is not None:
                        await doc.start()
                    joined_payload = await doc.request(
                        None,
                        rights,
                        {
                            "action": "join",
                            "resume": first.get("resume"),
                            "verified": first.get("verified") is True,
                            "binary": ws.subprotocol == "besprited.v1",
                            "headless": ws.subprotocol == "besprited.v1"
                            and first.get("headless") is True,
                            "capabilities": raw_caps,
                        },
                    )
                    doc.client_caps[queue] = (
                        set(raw_caps) if isinstance(raw_caps, list) else None
                    )
                    doc.client_ids[queue] = client_id
                    peers = doc.update_presence(client_id, user, {})
                    queue.put_nowait(
                        finish(
                            dict(
                                type="joined",
                                rights=rights,
                                clientId=client_id,
                                peers=peers,
                                watchExports=first.get("watchExports") is True,
                                **joined_payload,
                            )
                        )
                    )
                    doc.clients.add(queue)
                    if first.get("watchExports") is True:
                        doc.export_watchers.add(queue)
                    if first.get("watchPresence") is True or (
                        isinstance(raw_caps, list) and "presence-v1" in raw_caps
                    ):
                        doc.presence_watchers.add(queue)
                    doc.broadcast_ephemeral(
                        {"type": "presence", "peers": peers}, exclude=queue
                    )
            async for raw in ws:
                if time.monotonic() - window >= 1:
                    window = time.monotonic()
                    requests = 0
                requests += 1
                if requests > config.get("requestsPerSecond", 120):
                    await ws.close(1008, "Rate limit exceeded")
                    return
                r = json.loads(raw)
                if (
                    not isinstance(r, dict)
                    or not isinstance(r.get("id"), str)
                    or not 1 <= len(r["id"]) <= 128
                    or r.get("action") == "join"
                ):
                    return
                with request_trace(r, name, r.get("action"), doc) as finish:
                    if (
                        r.get("action") == "status"
                        and doc.proc
                        and doc.proc.returncode is None
                        and r.get("generation") == doc.generation
                    ):
                        # Status can report a busy writer. During recovery the
                        # partial history is private until replay completes.
                        if not await authorized():
                            return
                        if doc.restored:
                            await asyncio.wait_for(
                                queue.put(
                                    finish(
                                        dict(
                                            type="reply",
                                            id=r["id"],
                                            **await doc.request(user, rights, r),
                                        )
                                    )
                                ),
                                5,
                            )
                            continue
                    if r.get("action") == "presence":
                        if not await authorized():
                            return
                        try:
                            if r.get("generation") != doc.generation:
                                raise ValueError("Wrong generation")
                            doc.presence_watchers.add(queue)
                            peers = doc.update_presence(client_id, user, r)
                            doc.broadcast_ephemeral(
                                {"type": "presence", "peers": peers}, exclude=queue
                            )
                            result = {"ok": True, "peers": peers}
                        except (ValueError, KeyError, TypeError) as error:
                            result = {"error": str(error)}
                        await asyncio.wait_for(
                            queue.put(finish(dict(type="reply", id=r["id"], **result))),
                            5,
                        )
                        continue
                    if r.get("action") in ("save", "render", "inspect", "export", "export-sheet"):
                        try:
                            result = await doc.query(user, rights, r, authorized)
                        except (ValueError, KeyError, TypeError) as error:
                            result = {"error": str(error)}
                        except (TimeoutError, OSError, sqlite3.Error, RuntimeError):
                            result = {
                                "error": "Cannot complete document read or export. Check storage and retry."
                            }
                        await asyncio.wait_for(
                            queue.put(finish(dict(type="reply", id=r["id"], **result))),
                            5,
                        )
                        continue
                    async with doc.lock:
                        if not await authorized():
                            return
                        try:
                            if not doc.proc or doc.proc.returncode is not None:
                                await doc.start()
                            result = await doc.request(user, rights, r, authorized)
                        except PixelConflict as error:
                            result = {
                                "error": str(error),
                                "revision": error.revision,
                                "frame": error.frame,
                                "conflictRanges": error.ranges,
                            }
                            if isinstance(error, UndoConflict):
                                result["recoveryRevision"] = error.revision
                        except (ValueError, KeyError, TypeError) as error:
                            result = {"error": str(error)}
                        except Exception:
                            await doc.close()
                            raise
                    await asyncio.wait_for(
                        queue.put(finish(dict(type="reply", id=r["id"], **result))),
                        5,
                    )
        except (ValueError, KeyError, TypeError):
            # A normal close asks established clients to renew. Never loop
            # on an invalid generation, revision or resume digest.
            await ws.close(1008, "Invalid document request")
        except (TimeoutError, ConnectionClosed, asyncio.QueueFull):
            pass
        finally:
            if doc:
                doc.clients.discard(queue)
                doc.presence_watchers.discard(queue)
                doc.client_caps.pop(queue, None)
                cid = doc.client_ids.pop(queue, None)
                if cid is not None and cid in doc.presence:
                    del doc.presence[cid]
                    doc.broadcast_ephemeral(
                        {"type": "presence", "peers": list(doc.presence.values())}
                    )
                doc.export_watchers.discard(queue)
            if task:
                task.cancel()
                await asyncio.gather(task, return_exceptions=True)

    probes = [asyncio.create_task(probe(doc)) for doc in docs.values()]
    try:
        async with serve(
            client,
            **({"sock": listener} if listener else {"host": "127.0.0.1", "port": port}),
            origins=None if config.get("managedLocal") else [None, *config["origins"]],
            max_size=24 << 20,  # One compressed 4 Mi-pixel RGBA plane in base64.
            max_queue=8,
            subprotocols=["besprited.v1"],
            compression=None,
            process_request=static_routes(config),
        ):
            if ready is None:
                await asyncio.Future()
            else:
                ready()
                stamp = config_path.stat().st_ino
                last = time.monotonic()
                while time.monotonic() - last < config["idleSeconds"]:
                    await asyncio.sleep(1)
                    # A newly issued link needs time to load the editor and join.
                    latest = config_path.stat().st_ino
                    if latest != stamp or any(doc.clients for doc in docs.values()):
                        stamp = latest
                        last = time.monotonic()
    finally:
        for task in probes:
            task.cancel()
        await asyncio.gather(*probes, return_exceptions=True)
        for doc in docs.values():
            await doc.shutdown()


if __name__ == "__main__":
    os.umask(0o077)
    parser = argparse.ArgumentParser()
    parser.add_argument("worker")
    parser.add_argument("config", type=Path)
    parser.add_argument("state", type=Path)
    parser.add_argument("--port", type=int, default=18792)
    args = parser.parse_args()
    asyncio.run(
        run(
            json.loads(args.config.read_text()),
            args.worker,
            args.state,
            args.port,
            args.config,
        )
    )
