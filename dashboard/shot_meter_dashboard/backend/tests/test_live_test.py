import asyncio
import sqlite3
from contextlib import closing
from datetime import datetime
from types import SimpleNamespace

from ble_central.live_events import (
    EventLabels,
    ManualMark,
    SessionLabels,
    build_live_events,
    build_live_stream,
    build_raw_buckets,
    compute_accuracy,
)
from ble_central.models import Event, EventClass, RawBatch, RawSample, Session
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


def rest():
    """A raw sample at rest: 1 g on z, no rotation."""
    return RawSample(0, 0, 1024, 0, 0, 0, 0)


def spike():
    """A raw sample with a hard hit: about 11 g on z and about 600 dps of rotation."""
    return RawSample(0, 0, 1024 * 11, 4920, 0, 0, 0)


class FakeVM:
    """Just enough of the view model to run the start / stop commands."""

    def __init__(self, state="READY"):
        self.session = Session()
        self.device_state_name = state
        self.calls = []

    def new_session(self):
        self.calls.append("new_session")

    async def start_session(self):
        self.calls.append("start_session")

    async def stop_session(self):
        self.calls.append("stop_session")

    async def set_raw_stream(self, enabled):
        self.calls.append(("raw", enabled))


# ---- the event rows ----

def test_live_events_carry_the_values_and_times_the_page_shows():
    s = session_with(ev(0, 3250), ev(1, 5000, EventClass.PASS, cg=1523, dps=640, conf=71))
    rows = build_live_events(s)
    assert [r["idx"] for r in rows] == [0, 1]               # oldest first
    first = rows[0]
    assert first["clock"] == "2026-11-22T17:48:03.250"      # session start + device time
    assert first["t_ms"] == 3250 and first["t_s"] == 3.25
    assert first["name"] == "KICK" and first["class"] == 1
    assert first["peak_g"] == 9.2 and first["peak_dps"] == 202 and first["confidence"] == 50
    assert first["wrong"] is False and first["comment"] == ""
    assert rows[1]["name"] == "PASS" and rows[1]["peak_g"] == 15.23


def test_live_events_show_which_are_wrong_and_their_comments():
    s = session_with(ev(0, 1000), ev(1, 2000), ev(2, 3000))
    rows = build_live_events(s, {1}, {2: "wet ball"})
    assert [r["wrong"] for r in rows] == [False, True, False]
    assert [r["comment"] for r in rows] == ["", "", "wet ball"]


# ---- the raw rows ----

def test_raw_samples_are_bucketed_with_peak_values():
    s = session_with()
    samples = [rest()] * 22
    samples[10] = spike()
    s.raw_batches.append(RawBatch(1, 1000, tuple(samples)))     # 22 samples: about 100 ms
    s.raw_batches.append(RawBatch(2, 1100, (rest(),) * 22))
    rows = build_raw_buckets(s, window_s=30)
    assert [r["t_ms"] for r in rows] == [1000, 1100]
    first, second = rows
    assert first["n"] == 22
    assert abs(first["peak_g"] - 10.0) < 0.01             # |11 g - 1 g|
    assert abs(first["peak_dps"] - 600.0) < 0.5           # 4920 counts / 8.2
    assert first["peak_t_ms"] == 1045                     # 1000 + 10 samples at 220 Hz
    assert first["clock"] == "2026-11-22T17:48:01.000"
    assert second["peak_g"] == 0.0 and second["peak_dps"] == 0.0


def test_raw_window_keeps_only_recent_samples():
    s = session_with()
    s.raw_batches.append(RawBatch(1, 1000, (rest(),) * 22))
    s.raw_batches.append(RawBatch(2, 40000, (rest(),)))
    assert [r["t_ms"] for r in build_raw_buckets(s, window_s=30)] == [40000]
    assert [r["t_ms"] for r in build_raw_buckets(s, window_s=300)] == [1000, 40000]


def test_no_raw_rows_without_raw_data():
    assert build_raw_buckets(session_with(ev(0, 1000))) == []


# ---- accuracy ----

def test_accuracy_counts_wrong_and_missed_against_the_detector():
    a = compute_accuracy(detected=10, wrong=2, missed=1, reviewed=True)
    assert a["correct"] == 8
    assert abs(a["accuracy"] - 8 / 11) < 1e-9       # correct / (correct + wrong + missed)
    assert abs(a["precision"] - 0.8) < 1e-9         # correct / detected
    assert abs(a["recall"] - 8 / 9) < 1e-9          # correct / (correct + missed)


def test_accuracy_is_hidden_until_the_session_is_reviewed():
    a = compute_accuracy(detected=10, wrong=2, missed=1, reviewed=False)
    assert a["accuracy"] is None and a["precision"] is None and a["recall"] is None
    assert a["detected"] == 10 and a["wrong"] == 2 and a["missed"] == 1   # the counts are still shown


def test_accuracy_with_nothing_to_score_is_none():
    a = compute_accuracy(detected=0, wrong=0, missed=0, reviewed=True)
    assert a["accuracy"] is None and a["precision"] is None and a["recall"] is None


# ---- marking missed events by hand ----

def test_marking_and_unmarking_an_event():
    s = session_with(ev(0, 1000), ev(1, 5000))
    labels = EventLabels()
    assert labels.add_mark(s, 3000, 1) is None
    marks = labels.snapshot(s).marks
    assert [(m.id, m.t_ms, m.event_class) for m in marks] == [(1, 3000, 1)]
    assert labels.accuracy(s)["missed"] == 1
    assert labels.remove_mark(s, 1) is True
    assert labels.remove_mark(s, 1) is False
    assert labels.snapshot(s).marks == []


def test_marking_refuses_duplicates_and_bad_input():
    s = session_with(ev(0, 1000), ev(1, 5000))
    labels = EventLabels()
    assert labels.add_mark(s, 3000, 1) is None
    assert "already has an event" in labels.add_mark(s, 1100, 1)     # within 150 ms of the event at 1000
    assert "already marked" in labels.add_mark(s, 3100, 1)           # within 150 ms of the mark at 3000
    assert labels.add_mark(s, 3200, 3) is None                       # far enough away
    assert "moment" in labels.add_mark(s, -5, 1)
    assert "moment" in labels.add_mark(s, True, 1)
    assert "moment" in labels.add_mark(s, "3000", 1)
    assert "kind of event" in labels.add_mark(s, 9000, 0)            # UNKNOWN is not a choice
    assert "kind of event" in labels.add_mark(s, 9000, 99)
    assert "kind of event" in labels.add_mark(s, 9000, None)
    assert len(labels.snapshot(s).marks) == 2


def test_marks_are_kept_in_time_order():
    s = session_with()
    labels = EventLabels()
    labels.add_mark(s, 9000, 1)
    labels.add_mark(s, 2000, 2)
    assert [m.t_ms for m in labels.snapshot(s).marks] == [2000, 9000]


# ---- comments ----

def test_comments_on_events_marks_and_the_session():
    s = session_with(ev(0, 1000), ev(1, 5000))
    labels = EventLabels()
    labels.add_mark(s, 3000, 1)
    assert labels.set_comment(s, "event", 1, "  slipped on the grass  ") is None
    assert labels.set_comment(s, "mark", 1, "ball clipped my other foot") is None
    assert labels.set_comment(s, "session", None, "windy, wet pitch") is None
    snap = labels.snapshot(s)
    assert snap.event_comments == {1: "slipped on the grass"}
    assert snap.marks[0].comment == "ball clipped my other foot"
    assert snap.note == "windy, wet pitch"
    assert labels.set_comment(s, "event", 1, "") is None             # an empty comment clears it
    assert labels.snapshot(s).event_comments == {}


def test_comment_problems_are_reported():
    s = session_with(ev(0, 1000))
    labels = EventLabels()
    assert "no longer" in labels.set_comment(s, "event", 7, "x")
    assert "no longer" in labels.set_comment(s, "event", None, "x")
    assert "already gone" in labels.set_comment(s, "mark", 3, "x")
    assert "comment on" in labels.set_comment(s, "bogus", 0, "x")
    assert "comment first" in labels.set_comment(s, "session", None, 5)
    long_text = "a" * 900
    labels.set_comment(s, "event", 0, long_text)
    assert len(labels.snapshot(s).event_comments[0]) == 500          # long comments are cut


def test_a_new_session_starts_with_no_labels():
    first = session_with(ev(0, 1000))
    labels = EventLabels()
    labels.set_wrong(first, 0)
    labels.add_mark(first, 5000, 1)
    labels.set_comment(first, "session", None, "note")
    labels.set_reviewed(first, True)
    second = session_with(ev(0, 1000))
    snap = labels.snapshot(second)
    assert snap.wrong == set() and snap.marks == [] and snap.note == "" and snap.reviewed is False


def test_marking_wrong_works_and_refuses_unknown_events():
    s = session_with(ev(0, 1000))
    labels = EventLabels()
    assert labels.set_wrong(s, 0) is True
    assert labels.wrong_set(s) == {0}
    assert labels.set_wrong(s, 0, wrong=False) is True
    assert labels.wrong_set(s) == set()
    assert labels.set_wrong(s, 5) is False
    assert labels.set_wrong(s, -1) is False


def test_the_version_goes_up_on_every_change():
    s = session_with(ev(0, 1000))
    labels = EventLabels()
    labels.state_for(s)
    v = labels.version
    labels.set_wrong(s, 0)
    labels.add_mark(s, 5000, 1)
    labels.set_comment(s, "session", None, "x")
    labels.set_reviewed(s, True)
    assert labels.version == v + 4


# ---- the commands ----

def test_flag_and_unflag_commands_change_the_marks():
    s = session_with(ev(0, 1000), ev(1, 2000))
    vm = SimpleNamespace(session=s)
    labels = EventLabels()
    assert asyncio.run(run_command(vm, "flag_event", None, 1, True, labels)) is None
    assert labels.wrong_set(s) == {1}
    assert asyncio.run(run_command(vm, "unflag_event", None, 1, True, labels)) is None
    assert labels.wrong_set(s) == set()


def test_label_commands_need_live_test_mode():
    vm = SimpleNamespace(session=session_with(ev(0, 1000)))
    for name in ("flag_event", "mark_event", "set_comment", "set_reviewed"):
        message = asyncio.run(run_command(vm, name, None, 0, False, None))
        assert "--live-test" in message


def test_flag_rejects_a_bad_or_missing_event():
    vm = SimpleNamespace(session=session_with(ev(0, 1000)))
    labels = EventLabels()
    assert "Pick an event" in asyncio.run(run_command(vm, "flag_event", None, None, True, labels))
    assert "Pick an event" in asyncio.run(run_command(vm, "flag_event", None, True, True, labels))
    assert "no longer" in asyncio.run(run_command(vm, "flag_event", None, 9, True, labels))


def test_mark_and_comment_commands():
    s = session_with(ev(0, 1000), ev(1, 5000))
    vm = SimpleNamespace(session=s)
    labels = EventLabels()

    assert asyncio.run(run_command(vm, "mark_event", None, None, True, labels, {"t_ms": 3000, "cls": 3})) is None
    assert labels.snapshot(s).marks[0].event_class == 3
    assert "already has an event" in asyncio.run(
        run_command(vm, "mark_event", None, None, True, labels, {"t_ms": 1050, "cls": 1}))
    assert "kind of event" in asyncio.run(run_command(vm, "mark_event", None, None, True, labels, {"t_ms": 8000}))

    assert asyncio.run(run_command(vm, "set_comment", None, 0, True, labels,
                                   {"target": "event", "text": "slipped"})) is None
    assert asyncio.run(run_command(vm, "set_comment", None, 1, True, labels,
                                   {"target": "mark", "text": "other foot"})) is None
    assert asyncio.run(run_command(vm, "set_comment", None, None, True, labels,
                                   {"target": "session", "text": "windy"})) is None
    snap = labels.snapshot(s)
    assert snap.event_comments == {0: "slipped"} and snap.marks[0].comment == "other foot" and snap.note == "windy"

    assert asyncio.run(run_command(vm, "set_reviewed", None, None, True, labels, {"reviewed": True})) is None
    assert labels.snapshot(s).reviewed is True

    assert "Pick a mark" in asyncio.run(run_command(vm, "unmark_event", None, None, True, labels))
    assert asyncio.run(run_command(vm, "unmark_event", None, 1, True, labels)) is None
    assert "already gone" in asyncio.run(run_command(vm, "unmark_event", None, 1, True, labels))


def test_live_test_turns_the_raw_stream_on_with_a_session_and_off_at_stop():
    vm = FakeVM("READY")
    labels = EventLabels()
    assert asyncio.run(run_command(vm, "start_session", None, None, True, labels)) is None
    assert vm.calls == ["new_session", "start_session", ("raw", True)]
    vm.calls.clear()
    assert asyncio.run(run_command(vm, "stop_session", None, None, True, labels)) is None
    assert vm.calls == ["stop_session", ("raw", False)]


def test_normal_mode_does_not_touch_the_raw_stream():
    vm = FakeVM("READY")
    asyncio.run(run_command(vm, "start_session"))
    asyncio.run(run_command(vm, "stop_session"))
    assert vm.calls == ["new_session", "start_session", "stop_session"]


# ---- the stream the page draws ----

def test_live_stream_has_everything_the_page_needs():
    s = session_with(ev(0, 1000), ev(1, 5000))
    s.raw_batches.append(RawBatch(1, 4000, (rest(),) * 22))
    labels = EventLabels()
    labels.set_wrong(s, 1)
    labels.add_mark(s, 3000, 1)
    labels.set_comment(s, "mark", 1, "other foot")
    labels.set_comment(s, "session", None, "windy")
    labels.set_reviewed(s, True)

    stream = build_live_stream(s, labels, 30)
    assert [e["wrong"] for e in stream["events"]] == [False, True]
    assert stream["marks"] == [{
        "id": 1, "t_ms": 3000, "t_s": 3.0, "clock": "2026-11-22T17:48:03.000",
        "class": 1, "name": "KICK", "comment": "other foot",
    }]
    assert [r["t_ms"] for r in stream["raw"]] == [4000]
    assert stream["session"]["note"] == "windy" and stream["session"]["reviewed"] is True
    assert stream["session"]["started_at"] == "2026-11-22T17:48:00.000"
    acc = stream["session"]["accuracy"]
    assert acc["detected"] == 2 and acc["wrong"] == 1 and acc["missed"] == 1
    assert abs(acc["accuracy"] - 1 / 3) < 1e-9       # 1 correct / (1 correct + 1 wrong + 1 missed)


# ---- saving ----

def test_labels_raw_samples_and_the_review_are_saved_with_the_session(tmp_path):
    path = tmp_path / "s.db"
    db = SessionDatabase(path)
    s = session_with(ev(0, 1000), ev(1, 2000), ev(2, 3000))
    s.raw_batches.append(RawBatch(1, 1000, (RawSample(1, 2, 3, 4, 5, 6, 7), RawSample(8, 9, 10, 11, 12, 13, 14))))
    labels = SessionLabels(
        wrong={1},
        event_comments={0: "slipped"},
        marks=[ManualMark(1, 2500, 1, "missed kick, ball was wet")],
        note="windy",
        reviewed=True,
    )
    db.save_session(s, summary(), live_test=True, labels=labels)

    with closing(sqlite3.connect(path)) as conn:
        events = conn.execute("SELECT t_ms, wrong, comment FROM events ORDER BY t_ms").fetchall()
        marks = conn.execute("SELECT t_ms, event_class, comment FROM marks").fetchall()
        raw = conn.execute("SELECT t_ms, ax, ay, az, gx, gy, gz, temp FROM raw_samples ORDER BY t_ms").fetchall()
        row = conn.execute("SELECT note, reviewed, accuracy, wrong_count, missed_count, live_test FROM sessions").fetchone()
    assert events == [(1000, 0, "slipped"), (2000, 1, ""), (3000, 0, "")]
    assert marks == [(2500, 1, "missed kick, ball was wet")]
    assert len(raw) == 2
    assert raw[0] == (1000.0, 1, 2, 3, 4, 5, 6, 7)
    assert abs(raw[1][0] - 1004.5454) < 0.001 and raw[1][1:] == (8, 9, 10, 11, 12, 13, 14)
    assert row[0] == "windy" and row[1] == 1 and row[3] == 1 and row[4] == 1 and row[5] == 1
    assert abs(row[2] - 0.5) < 1e-9                 # (3 detected - 1 wrong) / (3 detected + 1 missed)

    listed = db.list_sessions()[0]
    assert listed["reviewed"] is True and listed["note"] == "windy" and listed["missed_count"] == 1


def test_a_session_with_only_marks_is_still_saved(tmp_path):
    db = SessionDatabase(tmp_path / "s.db")
    labels = SessionLabels(marks=[ManualMark(1, 2500, 1, "")])
    assert db.save_once(session_with(), summary(), labels=labels) is not None
    assert db.save_once(session_with(), summary()) is None        # nothing at all: not saved


def test_a_normal_session_has_no_labels_saved(tmp_path):
    path = tmp_path / "s.db"
    db = SessionDatabase(path)
    db.save_session(session_with(ev(0, 1000)), summary())
    with closing(sqlite3.connect(path)) as conn:
        assert conn.execute("SELECT wrong, comment FROM events").fetchall() == [(0, "")]
        assert conn.execute("SELECT COUNT(*) FROM marks").fetchone() == (0,)
        assert conn.execute("SELECT COUNT(*) FROM raw_samples").fetchone() == (0,)
    listed = db.list_sessions()[0]
    assert listed["live_test"] is False and listed["reviewed"] is False
    assert listed["accuracy"] is None and listed["note"] == ""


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

    db = SessionDatabase(path)           # opening it adds the new columns and tables
    old = db.list_sessions()[0]
    assert old["id"] == 1 and old["kicks"] == 2
    assert old["live_test"] is False and old["reviewed"] is False
    assert old["accuracy"] is None and old["note"] == "" and old["wrong_count"] == 0
    with closing(sqlite3.connect(path)) as conn:
        assert conn.execute("SELECT t_ms, wrong, comment FROM events").fetchall() == [(1000, 0, "")]
        assert conn.execute("SELECT COUNT(*) FROM marks").fetchone() == (0,)
        assert conn.execute("SELECT COUNT(*) FROM raw_samples").fetchone() == (0,)