import math

import pytest

from ble_central.heatmap import BASE_CELL_M, MAX_CELLS_PER_SIDE, build_heatmap
from ble_central.models import Event, EventClass, Telemetry

LAT0, LON0 = 41.6990, -86.2340


def fix(t_ms, east_m, north_m, quality=1, hdop_x10=12):
    lat = LAT0 + north_m / 111320.0
    lon = LON0 + east_m / (111320.0 * math.cos(math.radians(LAT0)))
    return Telemetry(quality, 0, t_ms, round(lat * 1e7), round(lon * 1e7), 300, 8, hdop_x10)


def test_needs_two_usable_fixes():
    assert build_heatmap([]) is None
    assert build_heatmap([fix(0, 0, 0)]) is None
    assert build_heatmap([fix(0, 0, 0, quality=0), fix(1000, 5, 0, quality=0)]) is None


def test_time_is_added_to_the_cell_the_player_was_in():
    # 10 s standing at (0, 0), then 5 s at 31.5 m east (the middle of a 3 m cell, clear of rounding at cell edges)
    tel = [fix(i * 1000, 0, 0) for i in range(11)] + [fix(11000 + i * 1000, 31.5, 0) for i in range(6)]
    h = build_heatmap(tel)
    assert h["cell_m"] == BASE_CELL_M
    cells = {(c, r): s for c, r, s in h["cells"]}
    assert cells[(0, 0)] == pytest.approx(10.0, abs=0.1)   # 10 s standing (+ a sliver of the 1 s run out of it)
    assert cells[(10, 0)] == pytest.approx(5.0, abs=0.1)   # 31.5 m / 3 m cells = column 10
    assert h["total_s"] == 16.0
    assert h["cols"] == 11 and h["rows"] == 1
    # the 1 s run between them is spread over every cell it crossed
    assert all((c, 0) in cells for c in range(11))


def test_gaps_bad_fixes_and_glitches_are_left_out():
    tel = [fix(0, 0, 0), fix(1000, 3, 0),
           fix(20000, 6, 0),                       # 19 s gap: lost fix, not counted
           fix(21000, 9, 0, hdop_x10=80),           # HDOP 8: skipped
           fix(22000, 5000, 0),                     # 5 km jump: glitch, dropped
           fix(23000, 9, 0), fix(24000, 12, 0)]
    h = build_heatmap(tel)
    assert h["dropped"] == 1 and h["fixes"] == 5
    assert h["total_s"] == 1.0 + 3.0 + 1.0    # 0->1 s, 20->23 s, 23->24 s


def test_a_big_area_gets_bigger_cells():
    tel = [fix(i * 1000, i * 4.0, 0) for i in range(60)]   # 236 m in a line
    h = build_heatmap(tel)
    assert h["cols"] <= MAX_CELLS_PER_SIDE + 1 and h["cell_m"] > BASE_CELL_M


def test_touches_are_placed_between_the_fixes_around_them():
    tel = [fix(0, 0, 0), fix(1000, 10, 0), fix(2000, 20, 0), fix(10000, 20, 30)]
    events = [Event(EventClass.KICK, 0, 1500, 1200, 800, 90, 0),     # halfway between 10 and 20 m east
              Event(EventClass.PASS, 1, 6000, 700, 600, 80, 0),      # in an 8 s gap: not placed
              Event(EventClass.TRAP, 2, 99000, 400, 100, 20, 0)]     # after the last fix: not placed
    h = build_heatmap(tel, events)
    assert len(h["events"]) == 1
    e = h["events"][0]
    assert e["name"] == "KICK" and abs(e["x"] - 15.0) < 0.1 and abs(e["y"] - 0.0) < 0.1


def test_the_snapshot_carries_the_heatmap():
    import json
    from ble_central.dashboard_state import build_snapshot
    from ble_central.mock_ble_manager import MockBLEManager
    from ble_central.view_model import DashboardViewModel
    vm = DashboardViewModel(MockBLEManager())
    assert build_snapshot(vm)["heatmap"] is None          # no GPS yet
    vm.session.telemetry.extend([fix(i * 1000, i * 2.0, 0) for i in range(5)])
    snap = build_snapshot(vm)
    assert snap["heatmap"]["fixes"] == 5
    json.dumps(snap)


def test_the_mock_player_wanders_a_pitch_sized_area():
    from ble_central.mock_ble_manager import MockBLEManager
    tel = []
    for i in range(600):
        lat, lon, cms = MockBLEManager._mock_position(float(i))
        tel.append(Telemetry(1, i, i * 1000, lat, lon, cms, 8, 12))
    h = build_heatmap(tel)
    assert 40 < h["width_m"] < 110 and 20 < h["height_m"] < 70
    assert all(0 < t.speed_cm_s < 900 for t in tel)       # under 9 m/s, a plausible running speed


# ---- field overlay (12/13) ----
from pathlib import Path

from ble_central.field import Field, load_field


def test_the_saved_field_is_a_full_size_pitch_running_north_south():
    f = load_field(Path(__file__).resolve().parent.parent / "field.json")
    assert 105 < f.length_m < 117 and 53 < f.width_m < 63
    assert abs(f.ux) < 0.05 and abs(abs(f.uy) - 1) < 0.01   # length runs north-south


def corner(east_m, north_m):
    return (LAT0 + north_m / 111320.0, LON0 + east_m / (111320.0 * math.cos(math.radians(LAT0))))


def test_corners_in_any_order_give_the_same_rotated_field():
    # a 100 x 60 m pitch turned 30 degrees from east
    a = math.radians(30)
    u, v = (math.cos(a), math.sin(a)), (-math.sin(a), math.cos(a))
    pts = [corner(sx * 50 * u[0] + sy * 30 * v[0], sx * 50 * u[1] + sy * 30 * v[1])
           for sx, sy in ((-1, -1), (1, 1), (1, -1), (-1, 1))]   # not in order around the field
    f = Field.from_corners("t", pts)
    assert abs(f.length_m - 100) < 0.1 and abs(f.width_m - 60) < 0.1
    # the centre spot lands in the middle, a corner on a corner
    lat, lon = corner(0, 0)
    x, y = f.to_field(lat, lon)
    assert abs(x - 50) < 0.1 and abs(y - 30) < 0.1
    x, y = f.to_field(*pts[1])
    assert min(abs(x), abs(x - 100)) < 0.1 and min(abs(y), abs(y - 60)) < 0.1


def test_on_the_field_the_heatmap_is_in_field_metres():
    f = Field.from_corners("Pitch", [corner(-50, -30), corner(50, -30), corner(50, 30), corner(-50, 30)])
    tel = [fix(i * 1000, -40 + i * 4.0, 10) for i in range(20)]          # a run along the pitch
    tel.append(fix(20_000, 0, 200))                                       # one fix far off the field
    h = build_heatmap(tel, [], f)
    fl = h["field"]
    assert fl["name"] == "Pitch" and abs(fl["length_m"] - 100) < 0.1 and fl["off_field"] == 1
    assert abs(h["width_m"] - (100 + 12)) < h["cell_m"] and fl["x"] == pytest.approx(6.0)
    assert h["field_elsewhere"] is None


def test_a_session_somewhere_else_keeps_the_north_up_map():
    far = Field.from_corners("Far", [corner(1000, 1000), corner(1100, 1000), corner(1100, 1060), corner(1000, 1060)])
    h = build_heatmap([fix(i * 1000, i * 2.0, 0) for i in range(5)], [], far)
    assert h["field"] is None and h["field_elsewhere"] == "Far"
    assert build_heatmap([fix(i * 1000, i * 2.0, 0) for i in range(5)])["field"] is None
