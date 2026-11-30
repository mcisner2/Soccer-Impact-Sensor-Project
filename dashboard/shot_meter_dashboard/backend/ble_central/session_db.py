"""Session database: keeps finished sessions in a SQLite file so they survive closing the app.

A session is saved automatically when the player presses Stop, and can be discarded later
from the Sessions page. Only what the dashboard needs is kept: a summary row, plus the
detected events and GPS readings.

Live-test mode also keeps what a person added while watching: the session tag (sessions.live_test),
the events marked wrong and their comments (events.wrong, events.comment), the events marked by hand
because the detector missed them (marks), the session note and accuracy, and every raw IMU sample
(raw_samples, stored as the sensor's raw counts so nothing is lost).
"""
from __future__ import annotations

import sqlite3
from contextlib import closing
from datetime import datetime
from pathlib import Path
from typing import Any, Dict, Iterator, List, Optional, Tuple, Union

from .live_events import SAMPLE_RATE_HZ, SessionLabels, compute_accuracy
from .models import Session

_SCHEMA = """
CREATE TABLE IF NOT EXISTS sessions (
    id            INTEGER PRIMARY KEY AUTOINCREMENT,
    started_at    TEXT NOT NULL,
    saved_at      TEXT NOT NULL,
    duration_s    REAL NOT NULL,
    kicks         INTEGER NOT NULL,
    events_total  INTEGER NOT NULL,
    peak_g        REAL,
    distance_m    REAL NOT NULL,
    avg_speed_mph REAL NOT NULL,
    max_speed_mph REAL NOT NULL,
    live_test     INTEGER NOT NULL DEFAULT 0,
    note          TEXT NOT NULL DEFAULT '',
    reviewed      INTEGER NOT NULL DEFAULT 0,
    accuracy      REAL,
    wrong_count   INTEGER NOT NULL DEFAULT 0,
    missed_count  INTEGER NOT NULL DEFAULT 0
);
CREATE TABLE IF NOT EXISTS events (
    session_id     INTEGER NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    seq            INTEGER NOT NULL,
    t_ms           INTEGER NOT NULL,
    event_class    INTEGER NOT NULL,
    peak_accel_cg  INTEGER NOT NULL,
    peak_gyro_dps  INTEGER NOT NULL,
    confidence     INTEGER NOT NULL,
    flags          INTEGER NOT NULL,
    wrong          INTEGER NOT NULL DEFAULT 0,
    comment        TEXT NOT NULL DEFAULT ''
);
CREATE TABLE IF NOT EXISTS telemetry (
    session_id   INTEGER NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    seq          INTEGER NOT NULL,
    t_ms         INTEGER NOT NULL,
    fix_quality  INTEGER NOT NULL,
    lat_e7       INTEGER NOT NULL,
    lon_e7       INTEGER NOT NULL,
    speed_cm_s   INTEGER NOT NULL,
    satellites   INTEGER NOT NULL,
    hdop_x10     INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS marks (
    session_id   INTEGER NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    t_ms         INTEGER NOT NULL,
    event_class  INTEGER NOT NULL,
    comment      TEXT NOT NULL DEFAULT ''
);
CREATE TABLE IF NOT EXISTS raw_samples (
    session_id   INTEGER NOT NULL REFERENCES sessions(id) ON DELETE CASCADE,
    t_ms         REAL NOT NULL,
    ax           INTEGER NOT NULL,
    ay           INTEGER NOT NULL,
    az           INTEGER NOT NULL,
    gx           INTEGER NOT NULL,
    gy           INTEGER NOT NULL,
    gz           INTEGER NOT NULL,
    temp         INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS events_by_session ON events(session_id);
CREATE INDEX IF NOT EXISTS telemetry_by_session ON telemetry(session_id);
CREATE INDEX IF NOT EXISTS marks_by_session ON marks(session_id);
CREATE INDEX IF NOT EXISTS raw_samples_by_session ON raw_samples(session_id);
"""

# Columns added after the first version of this file. CREATE TABLE IF NOT EXISTS leaves an older table
# as it was, so these are added to a database made by an earlier version.
_ADDED_COLUMNS = [
    ("sessions", "live_test", "INTEGER NOT NULL DEFAULT 0"),
    ("sessions", "note", "TEXT NOT NULL DEFAULT ''"),
    ("sessions", "reviewed", "INTEGER NOT NULL DEFAULT 0"),
    ("sessions", "accuracy", "REAL"),
    ("sessions", "wrong_count", "INTEGER NOT NULL DEFAULT 0"),
    ("sessions", "missed_count", "INTEGER NOT NULL DEFAULT 0"),
    ("events", "wrong", "INTEGER NOT NULL DEFAULT 0"),
    ("events", "comment", "TEXT NOT NULL DEFAULT ''"),
]


def _ensure_column(conn: sqlite3.Connection, table: str, column: str, definition: str) -> None:
    existing = {row["name"] for row in conn.execute(f"PRAGMA table_info({table})")}
    if column not in existing:
        conn.execute(f"ALTER TABLE {table} ADD COLUMN {column} {definition}")


def _raw_rows(session_id: int, session: Session) -> Iterator[Tuple[Any, ...]]:
    """Every raw sample of the session, one row each (a generator, so a long session is not copied)."""
    period = 1000.0 / SAMPLE_RATE_HZ
    for batch in session.raw_batches:
        for i, s in enumerate(batch.samples):
            yield (session_id, batch.t_ms + i * period, s.ax, s.ay, s.az, s.gx, s.gy, s.gz, s.temp)


class SessionDatabase:
    def __init__(self, path: Union[str, Path]) -> None:
        self._path = str(path)
        self._last_saved: Optional[Session] = None
        # Goes up on every save / discard, so the server knows when to resend the list.
        self.version = 0
        with closing(self._connect()) as conn, conn:
            conn.executescript(_SCHEMA)
            for table, column, definition in _ADDED_COLUMNS:
                _ensure_column(conn, table, column, definition)

    def _connect(self) -> sqlite3.Connection:
        conn = sqlite3.connect(self._path)
        conn.row_factory = sqlite3.Row
        conn.execute("PRAGMA foreign_keys = ON")  # needed so deleting a session deletes its rows
        return conn

    # --- writing ---
    def save_session(self, session: Session, summary: Dict[str, Any], live_test: bool = False,
                     labels: Optional[SessionLabels] = None) -> int:
        """Write one session (and its events / GPS readings / raw samples) to disk. Returns the new session id.

        `summary` is the dict from build_snapshot(); its numbers are stored as-is so the
        Sessions page can list sessions without recomputing anything.
        `labels` holds what a person added in live-test mode (see live_events.SessionLabels).
        """
        s = summary["session"]
        m = summary["movement"]
        wrong = set(labels.wrong) if labels else set()
        comments = dict(labels.event_comments) if labels else {}
        marks = list(labels.marks) if labels else []
        detected = len(session.events)
        wrong_count = len([i for i in wrong if 0 <= i < detected])
        reviewed = bool(labels and labels.reviewed)
        accuracy = compute_accuracy(detected, wrong_count, len(marks), True)["accuracy"] if reviewed else None

        with closing(self._connect()) as conn, conn:
            cur = conn.execute(
                "INSERT INTO sessions (started_at, saved_at, duration_s, kicks, events_total, peak_g,"
                " distance_m, avg_speed_mph, max_speed_mph, live_test, note, reviewed, accuracy,"
                " wrong_count, missed_count) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                (
                    session.started_at.isoformat(timespec="seconds"),
                    datetime.now().isoformat(timespec="seconds"),
                    s["duration_s"], s["kicks"], s["events_total"], s["peak_g"],
                    m["distance_m"], m["avg_speed_mph"], m["max_speed_mph"],
                    1 if live_test else 0,
                    labels.note if labels else "",
                    1 if reviewed else 0,
                    accuracy,
                    wrong_count,
                    len(marks),
                ),
            )
            session_id = cur.lastrowid
            conn.executemany(
                "INSERT INTO events (session_id, seq, t_ms, event_class, peak_accel_cg, peak_gyro_dps,"
                " confidence, flags, wrong, comment) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                [
                    (session_id, e.sequence_number, e.t_ms, int(e.event_class), e.peak_accel_centi_g,
                     e.peak_gyro_dps, e.confidence, e.flags, 1 if i in wrong else 0, comments.get(i, ""))
                    for i, e in enumerate(session.events)
                ],
            )
            conn.executemany(
                "INSERT INTO telemetry (session_id, seq, t_ms, fix_quality, lat_e7, lon_e7, speed_cm_s,"
                " satellites, hdop_x10) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
                [
                    (session_id, t.sequence_number, t.t_ms, t.fix_quality, t.lat_e7, t.lon_e7,
                     t.speed_cm_s, t.satellites, t.hdop_x10)
                    for t in session.telemetry
                ],
            )
            conn.executemany(
                "INSERT INTO marks (session_id, t_ms, event_class, comment) VALUES (?, ?, ?, ?)",
                [(session_id, mk.t_ms, mk.event_class, mk.comment) for mk in marks],
            )
            conn.executemany(
                "INSERT INTO raw_samples (session_id, t_ms, ax, ay, az, gx, gy, gz, temp)"
                " VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)",
                _raw_rows(session_id, session),
            )
        self.version += 1
        return session_id

    def save_once(self, session: Session, summary: Dict[str, Any], live_test: bool = False,
                  labels: Optional[SessionLabels] = None) -> Optional[int]:
        """Save this session unless it was already saved or has nothing in it.

        Pressing Stop twice must not create two copies, and a session with no events, no GPS readings,
        no raw samples and no hand marks (Stop pressed right after Start) is not worth keeping.
        Returns the new id, or None when nothing was saved.
        """
        if session is self._last_saved:
            return None
        has_marks = bool(labels and labels.marks)
        if not session.events and not session.telemetry and not session.raw_batches and not has_marks:
            return None
        session_id = self.save_session(session, summary, live_test=live_test, labels=labels)
        self._last_saved = session
        return session_id

    def delete_session(self, session_id: int) -> bool:
        """Discard a saved session. Returns False if there was no session with that id."""
        with closing(self._connect()) as conn, conn:
            deleted = conn.execute("DELETE FROM sessions WHERE id = ?", (session_id,)).rowcount > 0
        if deleted:
            self.version += 1
        return deleted

    # --- reading ---
    def list_sessions(self) -> List[Dict[str, Any]]:
        """All saved sessions, newest first (what the Sessions page shows)."""
        with closing(self._connect()) as conn:
            rows = conn.execute(
                "SELECT id, started_at, saved_at, duration_s, kicks, events_total, peak_g, distance_m,"
                " avg_speed_mph, max_speed_mph, live_test, note, reviewed, accuracy, wrong_count,"
                " missed_count FROM sessions ORDER BY id DESC"
            ).fetchall()
        sessions = [dict(row) for row in rows]
        for session in sessions:
            session["live_test"] = bool(session["live_test"])
            session["reviewed"] = bool(session["reviewed"])
        return sessions