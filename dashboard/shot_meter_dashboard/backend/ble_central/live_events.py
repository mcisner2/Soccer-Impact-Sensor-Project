"""Live-test support: a full, timestamped event log for the live page, the 'wrongly flagged' marks,
and the true class a person picked for each event.

Marks and true classes are kept per session in memory and written to the database when the session is saved.
Touch marks (12/02): a person can also mark "a touch happened now" with its true class, for touches the detector did
not report (most traps are under the 3.5 g floor). A mark's time is the wall clock minus the session start, the same
estimate the event clock uses, so it is only good to about a second; match it to the raw log's nearest peak afterwards.

Picking a true class also sets the mark: an event is wrong exactly when its true class differs from the
detected class. The old flag/unflag marks (wrong, true class unknown) still work.
They are keyed by the event's position in the session's event list (0 = first event), which is
unique even when the firmware restarts its sequence numbers.
"""
from __future__ import annotations

from datetime import datetime, timedelta
from typing import Any, Dict, List, Optional, Set

from .models import Session

# What a touch really was. The first four match the detector's class names; the rest have no detector class.
TRUTH_CLASSES = ("KICK", "PASS", "TRAP", "HARD_IMPACT", "MOVEMENT", "NOT_A_TOUCH")


def build_live_events(session: Session, wrong: Optional[Set[int]] = None,
                      truth: Optional[Dict[int, str]] = None) -> List[Dict[str, Any]]:
    """Every event in the session, oldest first, with the times the live page shows."""
    wrong = wrong or set()
    truth = truth or {}
    out: List[Dict[str, Any]] = []
    for idx, e in enumerate(session.events):
        # The device clock restarts with each recording and the app-side session starts at about the
        # same moment, so start + device time is a close estimate of the wall-clock time of the event.
        clock = session.started_at + timedelta(milliseconds=e.t_ms)
        out.append({
            "idx": idx,
            "seq": e.sequence_number,
            "t_ms": e.t_ms,
            "t_s": e.t_ms / 1000.0,
            "clock": clock.isoformat(timespec="milliseconds"),
            "class": int(e.event_class),
            "name": e.event_class_name,
            "peak_g": e.peak_accel_g,
            "peak_dps": e.peak_gyro_dps,
            "swing_dps": e.swing_dps,  # None for older firmware
            "confidence": e.confidence,
            "angle": e.impact_angle_deg,  # None for older firmware
            "wrong": idx in wrong,
            "truth": truth.get(idx),  # None = not labeled yet
        })
    return out


def build_live_marks(session: Session, marks: Optional[List[Dict[str, Any]]] = None) -> List[Dict[str, Any]]:
    """The touch marks of the session, oldest first, with the clock time the live page shows."""
    out: List[Dict[str, Any]] = []
    for m in marks or []:
        clock = session.started_at + timedelta(milliseconds=m["t_ms"])
        out.append({"id": m["id"], "t_ms": m["t_ms"], "clock": clock.isoformat(timespec="milliseconds"),
                    "truth": m["truth"]})
    return out


class EventLabels:
    """Which events of the current session were marked as wrongly flagged."""

    def __init__(self) -> None:
        self._session: Optional[Session] = None
        self._wrong: Set[int] = set()
        self._truth: Dict[int, str] = {}
        self._marks: List[Dict[str, Any]] = []
        self._next_mark = 0

    def _for(self, session: Session) -> None:
        # A new session object (new_session / reset) starts with no marks.
        if session is not self._session:
            self._session = session
            self._wrong = set()
            self._truth = {}
            self._marks = []
            self._next_mark = 0

    def marks(self, session: Session) -> List[Dict[str, Any]]:
        """Touch marks of the session (id, t_ms since the session start, truth), oldest first."""
        self._for(session)
        return self._marks

    def add_mark(self, session: Session, truth: str, now: Optional[datetime] = None) -> Optional[Dict[str, Any]]:
        """Mark a touch at `now` (default: the current time). None for an unknown class."""
        self._for(session)
        if truth not in TRUTH_CLASSES:
            return None
        now = now or datetime.now()
        t_ms = max(0, int(round((now - session.started_at).total_seconds() * 1000)))
        mark = {"id": self._next_mark, "t_ms": t_ms, "truth": truth}
        self._next_mark += 1
        self._marks.append(mark)
        return mark

    def remove_mark(self, session: Session, mark_id: int) -> bool:
        """Delete one touch mark. False if there is no mark with that id."""
        self._for(session)
        for i, m in enumerate(self._marks):
            if m["id"] == mark_id:
                del self._marks[i]
                return True
        return False

    def wrong_set(self, session: Session) -> Set[int]:
        self._for(session)
        return self._wrong

    def truth_map(self, session: Session) -> Dict[int, str]:
        """Event position -> true class, for the events that have been labeled."""
        self._for(session)
        return self._truth

    def set_truth(self, session: Session, idx: int, truth: Optional[str]) -> bool:
        """Label one event with its true class (None clears it). Returns False for a missing event or unknown class."""
        self._for(session)
        if not 0 <= idx < len(session.events):
            return False
        if truth is None:
            self._truth.pop(idx, None)
            self._wrong.discard(idx)
            return True
        if truth not in TRUTH_CLASSES:
            return False
        self._truth[idx] = truth
        if truth == session.events[idx].event_class_name:
            self._wrong.discard(idx)
        else:
            self._wrong.add(idx)
        return True

    def set_wrong(self, session: Session, idx: int, wrong: bool = True) -> bool:
        """Mark (or unmark) one event. Returns False if there is no event at that position."""
        marks = self.wrong_set(session)
        if not 0 <= idx < len(session.events):
            return False
        # a plain mark says nothing about the true class, so it replaces any label
        self._truth.pop(idx, None)
        if wrong:
            marks.add(idx)
        else:
            marks.discard(idx)
        return True