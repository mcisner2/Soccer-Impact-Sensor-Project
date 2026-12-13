"""Raw IMU text logger (--raw-log): file format, gaps, one file per session, and the server flow with the mock."""
import asyncio
import json

from aiohttp import WSMsgType
from aiohttp.test_utils import TestClient, TestServer

from ble_central import DashboardViewModel, MockBLEManager
from ble_central.packet_parser import encode_raw, encode_status
from ble_central.raw_logger import COLUMNS, RawTextLogger
from server import make_app


def data_lines(path):
    return [line.rstrip("\n").split("\t") for line in path.read_text().splitlines()
            if line and not line.startswith("#")][1:]  # drop the column header


def recording_vm():
    vm = DashboardViewModel(MockBLEManager())
    vm._handle_raw(encode_status(4, 0, 0, 4800, 250, 0), None)  # RECORDING
    return vm


def test_samples_are_written_with_raw_counts_and_converted_units(tmp_path):
    vm = recording_vm()
    log = RawTextLogger(tmp_path)
    vm.subscribe(lambda: log.update(vm.session))

    vm._handle_raw(encode_raw(0, 1000, [(1024, -2048, 512, 82, -164, 0, 0),
                                        (0, 0, 1024, 0, 0, 820, 3339)]), None)
    log.close()

    files = list(tmp_path.glob("raw_*.txt"))
    assert len(files) == 1
    lines = files[0].read_text().splitlines()
    assert lines[0].startswith("# raw IMU samples")
    assert lines[2].split("\t") == list(COLUMNS)

    rows = data_lines(files[0])
    assert len(rows) == 2
    first = dict(zip(COLUMNS, rows[0]))
    assert first["t_ms"] == "1000.0" and first["seq"] == "0"
    assert first["ax"] == "1024" and first["ay"] == "-2048"
    assert float(first["ax_g"]) == 1.0 and float(first["ay_g"]) == -2.0 and float(first["az_g"]) == 0.5
    assert float(first["gx_dps"]) == 10.0 and float(first["gy_dps"]) == -20.0
    assert abs(float(first["temp_c"]) - 21.0) < 1e-6

    second = dict(zip(COLUMNS, rows[1]))
    assert second["t_ms"] == "1004.5"  # 220 Hz spacing inside a packet
    assert float(second["gz_dps"]) == 100.0
    assert abs(float(second["temp_c"]) - 31.0) < 0.01


def test_missing_packets_are_noted_and_later_batches_append(tmp_path):
    vm = recording_vm()
    log = RawTextLogger(tmp_path)
    vm.subscribe(lambda: log.update(vm.session))

    sample = (0, 0, 1024, 0, 0, 0, 0)
    vm._handle_raw(encode_raw(0, 0, [sample]), None)
    vm._handle_raw(encode_raw(3, 30, [sample]), None)  # 1 and 2 lost
    log.close()

    text = next(tmp_path.glob("raw_*.txt")).read_text()
    assert "# gap: 2 packet(s) missing before seq 3" in text
    assert len(data_lines(next(tmp_path.glob("raw_*.txt")))) == 2


def test_a_new_session_starts_a_new_file(tmp_path):
    vm = recording_vm()
    log = RawTextLogger(tmp_path)
    vm.subscribe(lambda: log.update(vm.session))

    vm._handle_raw(encode_raw(0, 0, [(0, 0, 1024, 0, 0, 0, 0)]), None)
    vm.new_session()
    vm._handle_raw(encode_status(4, 0, 0, 4800, 250, 0), None)
    vm._handle_raw(encode_raw(0, 0, [(0, 0, 1024, 0, 0, 0, 0)]), None)
    log.close()

    assert len(list(tmp_path.glob("raw_*.txt"))) == 2


def test_no_file_without_raw_data(tmp_path):
    vm = recording_vm()
    log = RawTextLogger(tmp_path)
    vm.subscribe(lambda: log.update(vm.session))
    log.close()
    assert list(tmp_path.glob("*")) == []


def test_server_turns_raw_on_at_start_and_off_at_stop_and_writes_the_file(tmp_path):
    async def next_state(ws, until, timeout=3.0):
        end = asyncio.get_event_loop().time() + timeout
        while True:
            msg = await asyncio.wait_for(ws.receive(), timeout=max(0.01, end - asyncio.get_event_loop().time()))
            assert msg.type == WSMsgType.TEXT
            data = json.loads(msg.data)
            if data["type"] == "state" and until(data["data"]):
                return data["data"]

    async def go():
        ble = MockBLEManager(interval_s=0.02, step_delay_s=0.005, status_every=3, event_every=2,
                             telemetry_every=2, cal_duration_s=0.1, auto_start=False)
        app = make_app(ble, raw_log_dir=tmp_path)
        async with TestClient(TestServer(app)) as client:
            async with client.ws_connect("/ws") as ws:
                await next_state(ws, lambda s: s["connection"]["connected"])
                await ws.send_json({"cmd": "calibrate"})
                await next_state(ws, lambda s: s["device"]["state"] == "READY")
                await ws.send_json({"cmd": "start_session"})
                await next_state(ws, lambda s: s["device"]["recording"] and s["device"]["raw_stream_on"])
                await asyncio.sleep(0.3)
                await ws.send_json({"cmd": "stop_session"})
                return await next_state(ws, lambda s: s["device"]["state"] == "STOPPED"
                                        and not s["device"]["raw_stream_on"])

    state = asyncio.run(go())
    assert state["device"]["raw_stream_on"] is False
    files = list(tmp_path.glob("raw_*.txt"))
    assert len(files) == 1 and len(data_lines(files[0])) > 0
