"""Live dashboard server: BLE back end  ->  WebSocket  ->  Shot Meter front end.

  python server.py --mock                 # fake sensor, data flows immediately (best for demos)
  python server.py --mock --manual        # fake sensor, you press Calibrate then Start in the dashboard
  python server.py --real                 # real Group3Sensor over Bluetooth
  python server.py --mock --static ../frontend/dist   # serve the built front end (found automatically if it is next door)
  python server.py --mock --no-save       # do not keep sessions on disk
  python server.py --real --live-test     # live-test mode: the live page at /live (see below)

Then open http://localhost:8765 . The front end only ever talks to this server; it never sees
Bluetooth, bytes or packets. The server listens on localhost only unless you pass --host 0.0.0.0
(anyone who can reach the port can then send commands to the sensor).

Sessions are saved automatically when the player presses Stop, to a SQLite file (sessions.db next
to this file, or --db PATH). The front end can list them and discard one; see ble_central/session_db.py.

Live-test mode (--live-test) serves live_test.html at /live: one stream with the raw readings, the
detected events (highlighted) and the events you mark by hand, with comments, a session note and an
accuracy figure from the marks. The raw IMU stream is switched on when a session starts and off when it
stops. Everything is saved with the session on Stop.
"""
from __future__ import annotations

import argparse
import asyncio
import json
from pathlib import Path
from typing import Any, Dict, Optional
from urllib.parse import urlparse

from aiohttp import WSMsgType, web

from ble_central import BleakBLEManager, DashboardViewModel, MockBLEManager, NotConnectedError
from ble_central.dashboard_state import build_snapshot
from ble_central.live_events import DEFAULT_RAW_WINDOW_S, RAW_WINDOWS_S, EventLabels, build_live_stream
from ble_central.session_db import SessionDatabase

BLE_KEY = web.AppKey("ble")
VM_KEY = web.AppKey("vm", DashboardViewModel)
ARCHIVE_KEY = web.AppKey("archive", SessionDatabase)
LIVE_KEY = web.AppKey("live_test", bool)
LABELS_KEY = web.AppKey("labels", EventLabels)

PUSH_INTERVAL_S = 0.2
STATE_READY, STATE_STOPPED = "READY", "STOPPED"

# commands that only work in live-test mode
LABEL_COMMANDS = {"flag_event", "unflag_event", "mark_event", "unmark_event", "set_comment", "set_reviewed"}

# command name sent by the front end -> what to do
COMMANDS = {"connect", "disconnect", "calibrate", "recalibrate", "start_session", "stop_session", "new_session",
            "discard_session"} | LABEL_COMMANDS


def _origin_allowed(request: web.Request) -> bool:
    """Block other websites from driving the sensor through the user's browser."""
    origin = request.headers.get("Origin")
    if not origin:
        return True  # non-browser clients (scripts, tests)
    host = urlparse(origin).hostname
    return host in ("localhost", "127.0.0.1", "::1") or origin.split("//", 1)[-1] == request.host


def _is_int(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def _save_finished_session(vm: DashboardViewModel, archive: Optional[SessionDatabase],
                           live_test: bool = False, labels: Optional[EventLabels] = None) -> Optional[str]:
    """Save the current session if it has data and was not saved yet. Returns a message for the user."""
    if archive is None:
        return None
    snapshot = labels.snapshot(vm.session) if labels is not None else None
    saved_id = archive.save_once(vm.session, build_snapshot(vm), live_test=live_test, labels=snapshot)
    return "Session saved" if saved_id is not None else None


async def _set_raw_stream(vm: DashboardViewModel, live_test: bool, enabled: bool) -> None:
    """Live-test mode records the raw IMU stream for the length of a session."""
    if not live_test:
        return
    try:
        await vm.set_raw_stream(enabled)
    except NotConnectedError:
        pass


def _label_command(vm: DashboardViewModel, name: str, labels: EventLabels, arg: Any,
                   payload: Dict[str, Any]) -> Optional[str]:
    """Live-test mode: mark events wrong, mark missed events by hand, comment, and review."""
    session = vm.session
    if name in ("flag_event", "unflag_event"):
        if not _is_int(arg):
            return "Pick an event to mark"
        if not labels.set_wrong(session, arg, name == "flag_event"):
            return "That event is no longer in this session"
        return None
    if name == "mark_event":
        return labels.add_mark(session, payload.get("t_ms"), payload.get("cls"))
    if name == "unmark_event":
        if not _is_int(arg):
            return "Pick a mark to remove"
        return None if labels.remove_mark(session, arg) else "That mark is already gone"
    if name == "set_comment":
        return labels.set_comment(session, payload.get("target"), arg, payload.get("text"))
    if name == "set_reviewed":
        labels.set_reviewed(session, bool(payload.get("reviewed")))
        return None
    return None


async def run_command(vm: DashboardViewModel, name: str, archive: Optional[SessionDatabase] = None,
                      arg: Any = None, live_test: bool = False, labels: Optional[EventLabels] = None,
                      payload: Optional[Dict[str, Any]] = None) -> Optional[str]:
    """Execute one front-end command. Returns a message for the user (an error or a short
    confirmation), or None."""
    try:
        if name == "connect":
            await vm.connect_to_sensor()
        elif name == "disconnect":
            await vm.disconnect_from_sensor()
        elif name == "calibrate":
            await vm.start_calibration()
        elif name == "recalibrate":
            await vm.recalibrate()
        elif name == "start_session":
            # A new recording restarts the device clock, so begin a fresh app-side session --
            # but only if the sensor is able to start (otherwise keep what is on screen).
            state = vm.device_state_name
            if state in (STATE_READY, STATE_STOPPED):
                vm.new_session()
            await vm.start_session()
            await _set_raw_stream(vm, live_test, True)
        elif name == "stop_session":
            try:
                await vm.stop_session()
                await _set_raw_stream(vm, live_test, False)
            except NotConnectedError:
                # The sensor is gone, but whatever was recorded so far is still worth keeping.
                return _save_finished_session(vm, archive, live_test, labels) or "Not connected to the sensor yet"
            # Stopping saves the session automatically; it can be discarded from the Sessions page.
            return _save_finished_session(vm, archive, live_test, labels)
        elif name == "new_session":
            vm.new_session()
        elif name == "discard_session":
            if archive is None:
                return "Saving is turned off on this server"
            if isinstance(arg, bool) or not isinstance(arg, int):
                return "Pick a saved session to discard"
            return "Session discarded" if archive.delete_session(arg) else "That session was already gone"
        elif name in LABEL_COMMANDS:
            # Live-test mode only.
            if not live_test or labels is None:
                return "Start the server with --live-test to mark events"
            return _label_command(vm, name, labels, arg, payload or {})
    except NotConnectedError:
        return "Not connected to the sensor yet"
    return None


async def ws_handler(request: web.Request) -> web.WebSocketResponse:
    if not _origin_allowed(request):
        raise web.HTTPForbidden(text="origin not allowed")
    vm: DashboardViewModel = request.app[VM_KEY]
    archive: Optional[SessionDatabase] = request.app.get(ARCHIVE_KEY)
    live_test: bool = bool(request.app.get(LIVE_KEY, False))
    labels: Optional[EventLabels] = request.app.get(LABELS_KEY)
    view = {"raw_window_s": DEFAULT_RAW_WINDOW_S}   # how much recent raw data this page asked for
    ws = web.WebSocketResponse(heartbeat=20)
    await ws.prepare(request)

    async def pusher() -> None:
        last = None
        last_sessions_version = None
        last_live_key = None
        while not ws.closed:
            payload = json.dumps({"type": "state", "data": build_snapshot(vm)}, separators=(",", ":"))
            if payload != last:
                await ws.send_str(payload)
                last = payload
            # The saved-sessions list is sent on connect and again whenever one is saved or discarded.
            if archive is not None and archive.version != last_sessions_version:
                await ws.send_str(json.dumps({"type": "sessions", "data": archive.list_sessions()},
                                             separators=(",", ":")))
                last_sessions_version = archive.version
            # Live-test mode: the whole stream, sent again only when something in it changed.
            if live_test and labels is not None:
                session = vm.session
                labels.state_for(session)   # tie the labels to this session before reading their version
                live_key = (id(session), len(session.events), len(session.raw_batches),
                            labels.version, view["raw_window_s"])
                if live_key != last_live_key:
                    await ws.send_str(json.dumps(
                        {"type": "live_stream", "data": build_live_stream(session, labels, view["raw_window_s"])},
                        separators=(",", ":")))
                    last_live_key = live_key
            await asyncio.sleep(PUSH_INTERVAL_S)

    push_task = asyncio.create_task(pusher())
    try:
        async for msg in ws:
            if msg.type != WSMsgType.TEXT:
                continue
            try:
                data = json.loads(msg.data)
                cmd = data.get("cmd")
                arg = data.get("id")
            except (ValueError, AttributeError):
                data, cmd, arg = {}, None, None
            if cmd == "set_raw_window":
                # a view setting for this page only, not a command for the sensor
                if data.get("seconds") in RAW_WINDOWS_S:
                    view["raw_window_s"] = data["seconds"]
                continue
            if cmd not in COMMANDS:
                await ws.send_json({"type": "notice", "message": f"Unknown command: {cmd!r}"})
                continue
            message = await run_command(vm, cmd, archive, arg, live_test, labels, data)
            if message:
                await ws.send_json({"type": "notice", "message": message})
    finally:
        push_task.cancel()
    return ws


def make_app(ble, static_dir: Optional[Path] = None, auto_connect: bool = True,
             archive: Optional[SessionDatabase] = None, live_test: bool = False) -> web.Application:
    app = web.Application()
    app[BLE_KEY] = ble
    app[VM_KEY] = DashboardViewModel(ble)
    if archive is not None:
        app[ARCHIVE_KEY] = archive
    app[LIVE_KEY] = live_test
    if live_test:
        app[LABELS_KEY] = EventLabels()
    app.router.add_get("/ws", ws_handler)

    async def health(_request: web.Request) -> web.Response:
        return web.json_response({"ok": True})

    app.router.add_get("/api/health", health)

    if live_test:
        live_page = Path(__file__).resolve().parent / "live_test.html"

        async def live(_request: web.Request) -> web.FileResponse:
            return web.FileResponse(live_page)

        app.router.add_get("/live", live)

    if static_dir and (static_dir / "index.html").exists():
        index = static_dir / "index.html"
        if (static_dir / "assets").is_dir():
            app.router.add_static("/assets", static_dir / "assets")

        async def spa(_request: web.Request) -> web.FileResponse:
            # every screen (/, /sessions, /data) is the same single page
            return web.FileResponse(index)

        for path in ("/", "/sessions", "/data"):
            app.router.add_get(path, spa)

    async def on_startup(a: web.Application) -> None:
        if auto_connect:
            await a[VM_KEY].connect_to_sensor()

    async def on_cleanup(a: web.Application) -> None:
        await a[VM_KEY].disconnect_from_sensor()

    app.on_startup.append(on_startup)
    app.on_cleanup.append(on_cleanup)
    return app


def main() -> None:
    ap = argparse.ArgumentParser()
    mode = ap.add_mutually_exclusive_group(required=True)
    mode.add_argument("--mock", action="store_true", help="use the fake sensor")
    mode.add_argument("--real", action="store_true", help="use the real sensor over Bluetooth")
    ap.add_argument("--manual", action="store_true",
                    help="(mock) start un-calibrated so you press Calibrate, then Start, in the dashboard")
    ap.add_argument("--drop-every", type=int, default=0, help="(mock) lose every Nth packet")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8765)
    ap.add_argument("--static", type=Path, default=None, help="folder with the built front end (dist)")
    ap.add_argument("--db", type=Path, default=None, help="file to keep saved sessions in (default: sessions.db next to this file)")
    ap.add_argument("--no-save", action="store_true", help="do not save sessions to disk")
    ap.add_argument("--live-test", action="store_true",
                    help="live-test mode: the live page at /live with raw data, marking, comments and accuracy")
    args = ap.parse_args()

    here = Path(__file__).resolve().parent
    static = args.static or next((p for p in (here / "dist", here.parent / "frontend" / "dist", here.parent / "shot_meter_app" / "dist") if p.exists()), None)

    if args.mock:
        ble = MockBLEManager(interval_s=0.2, auto_start=not args.manual, cal_duration_s=3.0,
                             drop_every=args.drop_every, event_every=15, telemetry_every=5)
    else:
        ble = BleakBLEManager()

    db_path = args.db or here / "sessions.db"
    archive = None if args.no_save else SessionDatabase(db_path)

    app = make_app(ble, static, archive=archive, live_test=args.live_test)
    shown_host = 'localhost' if args.host == '127.0.0.1' else args.host
    print(f"Dashboard: http://{shown_host}:{args.port}"
          f"   (sensor: {'MOCK' if args.mock else 'REAL'}; front end: {static or 'not found - run the Vite dev server'})")
    print(f"Saved sessions: {'OFF' if archive is None else db_path}")
    if args.live_test:
        print(f"Live test page: http://{shown_host}:{args.port}/live")
    web.run_app(app, host=args.host, port=args.port, print=None)


if __name__ == "__main__":
    main()