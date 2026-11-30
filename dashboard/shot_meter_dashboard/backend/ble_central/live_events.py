"""Live-test support: the full timestamped stream for the live page, plus the labels a person adds.

The labels (events marked wrong, missed events marked by hand, comments, a session note, and the
reviewed flag) are kept per session in memory and written to the database when the session is saved.
They are keyed by the event's position in the session's event list (0 = first event), which is
unique even when the firmware restarts its sequence numbers.
"""
from __future__ import annotations

import math
from dataclasses import dataclass, field
from datetime import timedelta
from typing import Any, Dict, List, Optional, Set

from .models import EVENT_CLASS_NAMES, Session

# Raw IMU samples arrive as raw counts. These must match config::imuOdrHz, config::accelLsbPerG and
# config::gyroLsbPerDps in firmware/config.h.
SAMPLE_RATE_HZ = 220
ACCEL_LSB_PER_G = 1024.0
GYRO_LSB_PER_DPS = 8.2

BUCKET_MS = 100            # the live page shows one raw row per 100 ms (about 22 samples)
MARK_TOLERANCE_MS = 150    # a hand mark this close to a detected event (or another mark) is a duplicate
MAX_COMMENT_CHARS = 500
MAX_NOTE_CHARS = 2000
RAW_WINDOWS_S = (30, 120, 300)   # how much recent raw data the page can ask for
DEFAULT_RAW_WINDOW_S = 30


def _is_int(value: Any) -> bool:
    return isinstance(value, int) and not isinstance(value, bool)


def _clock(session: Session, t_ms: float) -> str:
    """Wall-clock time of a session time: the session's start plus the sensor's time."""
    return (session.started_at + timedelta(milliseconds=t_ms)).isoformat(timespec="milliseconds")


# ---- the stream the live page shows ----

def build_live_events(session: Session, wrong: Optional[Set[int]] = None,
                      comments: Optional[Dict[int, str]] = None) -> List[Dict[str, Any]]:
    """Every event in the session, oldest first, with the times the live page shows."""
    wrong = wrong or set()
    comments = comments or {}
    out: List[Dict[str, Any]] = []
    for idx, e in enumerate(session.events):
        out.append({
            "idx": idx,
            "seq": e.sequence_number,
            "t_ms": e.t_ms,
            "t_s": e.t_ms / 1000.0,
            "clock": _clock(session, e.t_ms),
            "class": int(e.event_class),
            "name": e.event_class_name,
            "peak_g": e.peak_accel_g,
            "peak_dps": e.peak_gyro_dps,
            "confidence": e.confidence,
            "wrong": idx in wrong,
            "comment": comments.get(idx, ""),
        })
    return out


def build_raw_buckets(session: Session, window_s: float = DEFAULT_RAW_WINDOW_S,
                      bucket_ms: int = BUCKET_MS) -> List[Dict[str, Any]]:
    """The raw IMU readings of the last `window_s` seconds, one row per `bucket_ms`.

    Each row holds the peak dynamic acceleration (| |a| - 1 g |, the same measure the detector uses),
    the peak rotation, and the time of that peak, which is what a hand mark is placed on.
    """
    batches = session.raw_batches
    if not batches:
        return []

    period = 1000.0 / SAMPLE_RATE_HZ
    last = batches[-1]
    end_ms = last.t_ms + len(last.samples) * period
    since = max(0.0, end_ms - window_s * 1000.0)

    # Walk back from the newest batch, so a long session does not make every push slower.
    recent = []
    for batch in reversed(batches):
        recent.append(batch)
        if batch.t_ms < since:
            break
    recent.reverse()

    buckets: Dict[int, Dict[str, Any]] = {}
    for batch in recent:
        for i, s in enumerate(batch.samples):
            t = batch.t_ms + i * period
            if t < since:
                continue
            ax, ay, az = s.ax / ACCEL_LSB_PER_G, s.ay / ACCEL_LSB_PER_G, s.az / ACCEL_LSB_PER_G
            gx, gy, gz = s.gx / GYRO_LSB_PER_DPS, s.gy / GYRO_LSB_PER_DPS, s.gz / GYRO_LSB_PER_DPS
            dyn = abs(math.sqrt(ax * ax + ay * ay + az * az) - 1.0)
            gyro = math.sqrt(gx * gx + gy * gy + gz * gz)
            key = int(t // bucket_ms)
            b = buckets.get(key)
            if b is None:
                buckets[key] = {"t_ms": key * bucket_ms, "peak_g": dyn, "peak_t_ms": t, "peak_dps": gyro, "n": 1}
            else:
                b["n"] += 1
                if dyn > b["peak_g"]:
                    b["peak_g"], b["peak_t_ms"] = dyn, t
                if gyro > b["peak_dps"]:
                    b["peak_dps"] = gyro

    rows: List[Dict[str, Any]] = []
    for key in sorted(buckets):
        b = buckets[key]
        rows.append({
            "t_ms": b["t_ms"],
            "peak_t_ms": int(round(b["peak_t_ms"])),
            "clock": _clock(session, b["t_ms"]),
            "peak_g": round(b["peak_g"], 3),
            "peak_dps": round(b["peak_dps"], 1),
            "n": b["n"],
        })
    return rows


# ---- accuracy ----

def compute_accuracy(detected: int, wrong: int, missed: int, reviewed: bool) -> Dict[str, Any]:
    """How well the detector did, from the labels.

    correct  = detected events that were not marked wrong
    accuracy = correct / (correct + wrong + missed)   (missed = events marked by hand)
    precision = correct / detected,  recall = correct / (correct + missed)
    The percentages are only given once the session is marked reviewed, because an event nobody
    looked at would otherwise count as correct.
    """
    correct = detected - wrong
    denominator = correct + wrong + missed

    def ratio(numerator: int, denom: int) -> Optional[float]:
        return numerator / denom if reviewed and denom > 0 else None

    return {
        "reviewed": reviewed,
        "detected": detected,
        "correct": correct,
        "wrong": wrong,
        "missed": missed,
        "accuracy": ratio(correct, denominator),
        "precision": ratio(correct, detected),
        "recall": ratio(correct, correct + missed),
    }


# ---- the labels ----

@dataclass
class ManualMark:
    """An event the detector missed, marked by hand."""

    id: int
    t_ms: int
    event_class: int
    comment: str = ""


@dataclass
class SessionLabels:
    """A copy of one session's labels, for saving to the database."""

    wrong: Set[int] = field(default_factory=set)
    event_comments: Dict[int, str] = field(default_factory=dict)
    marks: List[ManualMark] = field(default_factory=list)
    note: str = ""
    reviewed: bool = False


class _State:
    def __init__(self) -> None:
        self.wrong: Set[int] = set()
        self.comments: Dict[int, str] = {}
        self.marks: List[ManualMark] = []
        self.next_mark_id = 1
        self.note = ""
        self.reviewed = False


class EventLabels:
    """The labels of the current session. A new session object starts with none."""

    def __init__(self) -> None:
        self._session: Optional[Session] = None
        self._state = _State()
        self.version = 0   # goes up on every change, so the server knows when to resend the stream

    def state_for(self, session: Session) -> _State:
        if session is not self._session:
            self._session = session
            self._state = _State()
            self.version += 1
        return self._state

    def wrong_set(self, session: Session) -> Set[int]:
        return self.state_for(session).wrong

    def set_wrong(self, session: Session, idx: int, wrong: bool = True) -> bool:
        """Mark (or unmark) one event as wrongly flagged. Returns False if there is no event there."""
        st = self.state_for(session)
        if not 0 <= idx < len(session.events):
            return False
        if wrong:
            st.wrong.add(idx)
        else:
            st.wrong.discard(idx)
        self.version += 1
        return True

    def add_mark(self, session: Session, t_ms: Any, event_class: Any) -> Optional[str]:
        """Mark a moment as an event the detector missed. Returns a message if it was refused."""
        st = self.state_for(session)
        if not _is_int(t_ms) or t_ms < 0:
            return "Pick a moment to mark"
        if not _is_int(event_class) or event_class == 0 or event_class not in EVENT_CLASS_NAMES:
            return "Pick what kind of event it was"
        for e in session.events:
            if abs(e.t_ms - t_ms) <= MARK_TOLERANCE_MS:
                return "The detector already has an event there"
        for m in st.marks:
            if abs(m.t_ms - t_ms) <= MARK_TOLERANCE_MS:
                return "That moment is already marked"
        st.marks.append(ManualMark(st.next_mark_id, t_ms, event_class))
        st.next_mark_id += 1
        st.marks.sort(key=lambda m: m.t_ms)
        self.version += 1
        return None

    def remove_mark(self, session: Session, mark_id: Any) -> bool:
        st = self.state_for(session)
        before = len(st.marks)
        st.marks = [m for m in st.marks if m.id != mark_id]
        if len(st.marks) == before:
            return False
        self.version += 1
        return True

    def set_comment(self, session: Session, target: Any, ident: Any, text: Any) -> Optional[str]:
        """Set or clear a comment on an event, a hand mark, or the whole session. Returns a message if refused."""
        st = self.state_for(session)
        if not isinstance(text, str):
            return "Type a comment first"
        text = text.strip()
        if target == "session":
            st.note = text[:MAX_NOTE_CHARS]
        elif target == "event":
            if not _is_int(ident) or not 0 <= ident < len(session.events):
                return "That event is no longer in this session"
            if text:
                st.comments[ident] = text[:MAX_COMMENT_CHARS]
            else:
                st.comments.pop(ident, None)
        elif target == "mark":
            mark = next((m for m in st.marks if m.id == ident), None)
            if mark is None:
                return "That mark is already gone"
            mark.comment = text[:MAX_COMMENT_CHARS]
        else:
            return "Pick something to comment on"
        self.version += 1
        return None

    def set_reviewed(self, session: Session, reviewed: bool) -> None:
        self.state_for(session).reviewed = bool(reviewed)
        self.version += 1

    def snapshot(self, session: Session) -> SessionLabels:
        st = self.state_for(session)
        return SessionLabels(
            wrong=set(st.wrong),
            event_comments=dict(st.comments),
            marks=[ManualMark(m.id, m.t_ms, m.event_class, m.comment) for m in st.marks],
            note=st.note,
            reviewed=st.reviewed,
        )

    def accuracy(self, session: Session) -> Dict[str, Any]:
        st = self.state_for(session)
        detected = len(session.events)
        wrong = len([i for i in st.wrong if 0 <= i < detected])
        return compute_accuracy(detected, wrong, len(st.marks), st.reviewed)


def build_live_stream(session: Session, labels: EventLabels,
                      raw_window_s: float = DEFAULT_RAW_WINDOW_S) -> Dict[str, Any]:
    """Everything the live page draws: events, hand marks, the recent raw rows, and the session labels."""
    st = labels.state_for(session)
    marks = [{
        "id": m.id,
        "t_ms": m.t_ms,
        "t_s": m.t_ms / 1000.0,
        "clock": _clock(session, m.t_ms),
        "class": m.event_class,
        "name": EVENT_CLASS_NAMES[m.event_class],
        "comment": m.comment,
    } for m in st.marks]
    return {
        "events": build_live_events(session, st.wrong, st.comments),
        "marks": marks,
        "raw": build_raw_buckets(session, raw_window_s),
        "session": {
            "started_at": session.started_at.isoformat(timespec="milliseconds"),
            "note": st.note,
            "reviewed": st.reviewed,
            "accuracy": labels.accuracy(session),
        },
    }