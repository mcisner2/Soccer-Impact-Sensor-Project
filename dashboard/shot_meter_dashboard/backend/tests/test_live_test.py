import asyncio
import sqlite3
from contextlib import closing
from datetime import datetime
from types import SimpleNamespace

from ble_central.live_events import EventLabels, build_live_events
from ble_central.models import Event, EventClass, Session
from ble_central.session_db import SessionDatabase
from server import run_command


def ev(seq, t_ms, cls=EventClass.KICK, cg=920, dps=202, conf=50):
    return Event(cls, seq, t_ms, cg, dps, conf, 0)


def session_with(*events):
    s = Session(started_at=datetime(2026, 11, 22, 17, 48, 0))
    s.events.extend(events)
    return s


def summary():
    return {
        "session": {"duration_s": 12.5, "kicks": 1, "events_total": 3, "peak_g": 15.0},
        "movement": {"distance_m": 40.0, "avg_speed_mph": 3.0, "max_speed_mph": 8.0},
    }


# ---- the live event log ----

def test_live_events_carry_the_values_and_times_the_page_shows():
    s = session_with(ev(0, 3250), ev(1, 5000, EventClass.PASS, cg=1523, dps=640, conf=71))
    rows = build_live_events(s)
    assert [r["idx"] for r in rows] == [0, 1]               # oldest first
    first = rows[0]
    assert first["clock"] == "2026-11-22T17:48:03.250"      # session start + device time
    assert first["t_ms"] == 3250 and first["t_s"] == 3.25
    assert first["name"] == "KICK" and first["class"] == 1
    assert first["peak_g"] == 9.2 and first["peak_dps"] == 202 and first["confidence"] == 50
    assert first["wrong"] is False
    assert rows[1]["name"] == "PASS" and rows[1]["peak_g"] == 15.23


def test_live_events_show_which_events_are_marked_wrong():
    s = session_with(ev(0, 1000), ev(1, 2000), ev(2, 3000))
    rows = build_live_events(s, {1})
    assert [r["wrong"] for r in rows] == [False, True, False]


# ---- marking ----

def test_marking_and_unmarking_an_event():
    s = session_with(ev(0, 1000), ev(1, 2000))
    labels = EventLabels()
    assert labels.set_wrong(s, 1) is True
    assert labels.wrong_set(s) == {1}
    assert labels.set_wrong(s, 1, wrong=False) is True
    assert labels.wrong_set(s) == set()


def test_marking_an_event_that_does_not_exist_is_refused():
    s = session_with(ev(0, 1000))
    labels = EventLabels()
    assert labels.set_wrong(s, 5) is False
    assert labels.set_wrong(s, -1) is False
    assert labels.wrong_set(s) == set()


def test_a_new_session_starts_with_no_marks():
    first = session_with(ev(0, 1000))
    labels = EventLabels()
    labels.set_wrong(first, 0)
    second = session_with(ev(0, 1000))
    assert labels.wrong_set(second) == set()


# ---- the commands ----

def test_flag_and_unflag_commands_change_the_marks():
    s = session_with(ev(0, 1000), ev(1, 2000))
    vm = SimpleNamespace(session=s)
    labels = EventLabels()
    assert asyncio.run(run_command(vm, "flag_event", None, 1, True, labels)) is None
    assert labels.wrong_set(s) == {1}
    assert asyncio.run(run_command(vm, "unflag_event", None, 1, True, labels)) is None
    assert labels.wrong_set(s) == set()


def test_marking_needs_live_test_mode():
    vm = SimpleNamespace(session=session_with(ev(0, 1000)))
    message = asyncio.run(run_command(vm, "flag_event", None, 0, False, None))
    assert "--live-test" in message


def test_marking_rejects_a_bad_or_missing_event():
    s = session_with(ev(0, 1000))
    vm = SimpleNamespace(session=s)
    labels = EventLabels()
    assert "Pick an event" in asyncio.run(run_command(vm, "flag_event", None, None, True, labels))
    assert "Pick an event" in asyncio.run(run_command(vm, "flag_event", None, True, True, labels))
    assert "no longer" in asyncio.run(run_command(vm, "flag_event", None, 9, True, labels))


# ---- saving ----

def test_marks_and_the_live_test_tag_are_saved_with_the_session(tmp_path):
    path = tmp_path / "s.db"
    db = SessionDatabase(path)
    s = session_with(ev(0, 1000), ev(1, 2000), ev(2, 3000))
    db.save_session(s, summary(), live_test=True, wrong_events={1})
    with closing(sqlite3.connect(path)) as conn:
        rows = conn.execute("SELECT t_ms, wrong FROM events ORDER BY t_ms").fetchall()
    assert rows == [(1000, 0), (2000, 1), (3000, 0)]
    assert db.list_sessions()[0]["live_test"] is True


def test_a_normal_session_is_not_tagged_and_has_no_marks(tmp_path):
    path = tmp_path / "s.db"
    db = SessionDatabase(path)
    db.save_session(session_with(ev(0, 1000)), summary())
    with closing(sqlite3.connect(path)) as conn:
        assert conn.execute("SELECT wrong FROM events").fetchall() == [(0,)]
    assert db.list_sessions()[0]["live_test"] is False


def test_an_older_database_gets_the_new_columns_and_keeps_its_rows(tmp_path):
    path = tmp_path / "old.db"
    with closing(sqlite3.connect(path)) as conn:
        conn.executescript("""
            CREATE TABLE sessions (
                id INTEGER PRIMARY KEY AUTOINCREMENT,
                started_at TEXT NOT NULL, saved_at TEXT NOT NULL, duration_s REAL NOT NULL,
                kicks INTEGER NOT NULL, events_total INTEGER NOT NULL, peak_g REAL,
                distance_m REAL NOT NULL, avg_speed_mph REAL NOT NULL, max_speed_mph REAL NOT NULL
            );
            CREATE TABLE events (
                session_id INTEGER NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
                seq INTEGER NOT NULL, t_ms INTEGER NOT NULL, event_class INTEGER NOT NULL,
                peak_accel_cg INTEGER NOT NULL, peak_gyro_dps INTEGER NOT NULL,
                confidence INTEGER NOT NULL, flags INTEGER NOT NULL
            );
            INSERT INTO sessions VALUES (1, '2026-11-01T10:00:00', '2026-11-01T10:05:00', 300.0, 2, 2, 15.0, 100.0, 3.0, 8.0);
            INSERT INTO events VALUES (1, 1, 1000, 1, 1500, 900, 80, 0);
        """)
        conn.commit()

    db = SessionDatabase(path)           # opening it adds the two columns
    old = db.list_sessions()[0]
    assert old["id"] == 1 and old["kicks"] == 2 and old["live_test"] is False
    with closing(sqlite3.connect(path)) as conn:
        assert conn.execute("SELECT t_ms, wrong FROM events").fetchall() == [(1000, 0)]

# ---- true-class labels ----

def test_picking_the_detected_class_is_correct_and_another_class_is_wrong():
    s = session_with(ev(0, 1000, EventClass.PASS), ev(1, 2000, EventClass.PASS))
    labels = EventLabels()
    assert labels.set_truth(s, 0, "PASS") is True
    assert labels.set_truth(s, 1, "HARD_IMPACT") is True
    assert labels.truth_map(s) == {0: "PASS", 1: "HARD_IMPACT"}
    assert labels.wrong_set(s) == {1}
    rows = build_live_events(s, labels.wrong_set(s), labels.truth_map(s))
    assert [(r["truth"], r["wrong"]) for r in rows] == [("PASS", False), ("HARD_IMPACT", True)]


def test_relabeling_and_clearing_a_label_updates_the_mark():
    s = session_with(ev(0, 1000, EventClass.KICK))
    labels = EventLabels()
    labels.set_truth(s, 0, "MOVEMENT")
    assert labels.wrong_set(s) == {0}
    labels.set_truth(s, 0, "KICK")
    assert labels.wrong_set(s) == set()
    labels.set_truth(s, 0, "PASS")
    labels.set_truth(s, 0, None)
    assert labels.truth_map(s) == {} and labels.wrong_set(s) == set()


def test_unknown_classes_and_missing_events_are_refused():
    s = session_with(ev(0, 1000))
    labels = EventLabels()
    assert labels.set_truth(s, 0, "BICYCLE_KICK") is False
    assert labels.set_truth(s, 3, "KICK") is False
    assert labels.truth_map(s) == {}


def test_a_plain_mark_replaces_a_label():
    s = session_with(ev(0, 1000, EventClass.PASS))
    labels = EventLabels()
    labels.set_truth(s, 0, "PASS")
    labels.set_wrong(s, 0)
    assert labels.truth_map(s) == {} and labels.wrong_set(s) == {0}


def test_a_new_session_starts_with_no_labels():
    first = session_with(ev(0, 1000))
    labels = EventLabels()
    labels.set_truth(first, 0, "TRAP")
    assert labels.truth_map(session_with(ev(0, 1000))) == {}


def test_label_command():
    s = session_with(ev(0, 1000, EventClass.PASS))
    vm = SimpleNamespace(session=s)
    labels = EventLabels()
    assert asyncio.run(run_command(vm, "label_event", None, 0, True, labels, None, "MOVEMENT")) is None
    assert labels.truth_map(s) == {0: "MOVEMENT"} and labels.wrong_set(s) == {0}
    assert asyncio.run(run_command(vm, "label_event", None, 0, True, labels, None, "")) is None
    assert labels.truth_map(s) == {}
    assert "Unknown class" in asyncio.run(run_command(vm, "label_event", None, 0, True, labels, None, "X"))
    assert "Pick an event" in asyncio.run(run_command(vm, "label_event", None, None, True, labels, None, "PASS"))
    assert "no longer" in asyncio.run(run_command(vm, "label_event", None, 4, True, labels, None, "PASS"))
    assert "--live-test" in asyncio.run(run_command(vm, "label_event", None, 0, False, None, None, "PASS"))


def test_true_classes_are_saved_with_the_session(tmp_path):
    path = tmp_path / "s.db"
    db = SessionDatabase(path)
    s = session_with(ev(0, 1000), ev(1, 2000), ev(2, 3000))
    db.save_session(s, summary(), live_test=True, wrong_events={1}, truth_events={0: "KICK", 1: "HARD_IMPACT"})
    with closing(sqlite3.connect(path)) as conn:
        rows = conn.execute("SELECT t_ms, wrong, truth FROM events ORDER BY t_ms").fetchall()
    assert rows == [(1000, 0, "KICK"), (2000, 1, "HARD_IMPACT"), (3000, 0, None)]


# ---- touch marks (touches the detector may have missed) ----

from datetime import timedelta  # noqa: E402

from ble_central.live_events import build_live_marks  # noqa: E402


def test_a_mark_is_timed_from_the_session_start():
    s = session_with()
    labels = EventLabels()
    m = labels.add_mark(s, "TRAP", now=s.started_at + timedelta(seconds=12.345))
    assert m["t_ms"] == 12345 and m["truth"] == "TRAP"
    rows = build_live_marks(s, labels.marks(s))
    assert rows == [{"id": 0, "t_ms": 12345, "clock": "2026-11-22T17:48:12.345", "truth": "TRAP"}]


def test_marks_can_be_removed_and_unknown_classes_are_refused():
    s = session_with()
    labels = EventLabels()
    a = labels.add_mark(s, "TRAP", now=s.started_at + timedelta(seconds=1))
    labels.add_mark(s, "MOVEMENT", now=s.started_at + timedelta(seconds=2))
    assert labels.add_mark(s, "BICYCLE_KICK") is None
    assert labels.remove_mark(s, a["id"]) is True
    assert labels.remove_mark(s, a["id"]) is False
    assert [m["truth"] for m in labels.marks(s)] == ["MOVEMENT"]


def test_a_new_session_starts_with_no_touch_marks():
    labels = EventLabels()
    first = session_with()
    labels.add_mark(first, "TRAP")
    assert labels.marks(session_with()) == []


def test_mark_command_needs_a_recording_session():
    s = session_with()
    labels = EventLabels()
    idle = SimpleNamespace(session=s, device_state_name="READY")
    assert "Start a session" in asyncio.run(run_command(idle, "mark_touch", None, None, True, labels, None, "TRAP"))
    rec = SimpleNamespace(session=s, device_state_name="RECORDING")
    assert asyncio.run(run_command(rec, "mark_touch", None, None, True, labels, None, "TRAP")) is None
    assert "Unknown class" in asyncio.run(run_command(rec, "mark_touch", None, None, True, labels, None, "X"))
    assert "--live-test" in asyncio.run(run_command(rec, "mark_touch", None, None, False, None, None, "TRAP"))
    mark_id = labels.marks(s)[0]["id"]
    assert asyncio.run(run_command(rec, "unmark_touch", None, mark_id, True, labels)) is None
    assert labels.marks(s) == []
    assert "already gone" in asyncio.run(run_command(rec, "unmark_touch", None, mark_id, True, labels))


def test_touch_marks_are_saved_with_the_session(tmp_path):
    path = tmp_path / "s.db"
    db = SessionDatabase(path)
    s = session_with(ev(0, 1000))
    db.save_session(s, summary(), live_test=True, touch_marks=[{"id": 0, "t_ms": 4200, "truth": "TRAP"}])
    with closing(sqlite3.connect(path)) as conn:
        assert conn.execute("SELECT t_ms, truth FROM touch_marks").fetchall() == [(4200, "TRAP")]


def test_a_session_with_only_marks_is_still_saved(tmp_path):
    db = SessionDatabase(tmp_path / "s.db")
    assert db.save_once(session_with(), summary(), live_test=True,
                        touch_marks=[{"id": 0, "t_ms": 500, "truth": "TRAP"}]) is not None


def test_soft_touch_candidates_show_on_the_live_page_and_can_be_labeled():
    s = session_with(ev(0, 1000, EventClass.SOFT_TOUCH, cg=250, dps=100, conf=10))
    labels = EventLabels()
    assert build_live_events(s)[0]["name"] == "SOFT_TOUCH"
    assert labels.set_truth(s, 0, "TRAP") is True
    assert labels.truth_map(s) == {0: "TRAP"}
