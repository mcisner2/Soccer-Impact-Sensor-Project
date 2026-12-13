"""GPS heatmap: where the player spent time during a session, and where each touch happened.

Positions come from the telemetry packets (spec 6.4). They are turned into metres on a flat local grid around the
session's median position (fine over a pitch: the error of treating ~100 m of Earth as flat is millimetres), then
time is added up per grid cell. North is up; the pitch's own orientation is unknown, so nothing is rotated.

Assumptions (tune with real data):
  * only fixes are used (fix_quality > 0), and fixes with HDOP above MAX_HDOP are skipped (poor geometry, metres off);
  * a fix more than MAX_RADIUS_M from the median position is treated as a glitch and dropped;
  * time between two fixes is spread evenly along the straight line between them (so a fast run between two
    fixes still colours every cell it crossed), unless the gap is longer than MAX_GAP_S (lost fix);
  * cells are BASE_CELL_M wide, made larger when the area is big so no side has more than MAX_CELLS_PER_SIDE cells;
  * a touch is placed at the position interpolated between the fixes around it, if they are at most EVENT_MAX_GAP_S
    apart; touches outside the GPS track (no fix yet, or a long gap) are left off the map.
The MTK3339 is good to about 3 m in the open, so cells smaller than that would only show noise.

With a saved field (field.py), positions are drawn in field metres instead: x along the pitch, y across it, the grid
covering the field plus FIELD_MARGIN_M on each side, and the field's size is sent so the dashboard can draw its lines.
That only happens when at least FIELD_MIN_SHARE of the fixes fall on or near the field; a session somewhere else falls
back to the north-up map. Fixes beyond the margin are left off (counted in "off_field").
"""
from __future__ import annotations

import math
from bisect import bisect_left
from statistics import median
from typing import Any, Dict, List, Optional, Sequence

from .field import Field
from .models import Event, Telemetry

M_PER_DEG_LAT = 111_320.0
BASE_CELL_M = 3.0
MAX_CELLS_PER_SIDE = 48
MAX_HDOP = 5.0
MAX_RADIUS_M = 250.0
MAX_GAP_S = 5.0
EVENT_MAX_GAP_S = 3.0
MAX_EVENTS = 300
FIELD_MARGIN_M = 6.0
FIELD_NEAR_M = 15.0       # "near the field" for deciding whether the session was played on it
FIELD_MIN_SHARE = 0.5


def _usable(t: Telemetry) -> bool:
    if not t.has_fix:
        return False
    # hdop_x10 255 = not reported: keep the fix rather than lose every point from a module that leaves it out
    return t.hdop_x10 == 255 or t.hdop_x10 / 10.0 <= MAX_HDOP


def build_heatmap(telemetry: Sequence[Telemetry], events: Sequence[Event] = (),
                  field: Optional[Field] = None) -> Optional[Dict[str, Any]]:
    """Time per grid cell (seconds) and touch positions, or None with fewer than two usable fixes."""
    fixes = sorted((t for t in telemetry if _usable(t)), key=lambda t: t.t_ms)
    if len(fixes) < 2:
        return None

    on_field = False
    off_field = 0
    if field is not None:
        fpts = [(t.t_ms / 1000.0, *field.to_field(t.latitude, t.longitude)) for t in fixes]
        near = sum(1 for _, x, y in fpts
                   if -FIELD_NEAR_M <= x <= field.length_m + FIELD_NEAR_M and -FIELD_NEAR_M <= y <= field.width_m + FIELD_NEAR_M)
        on_field = near >= FIELD_MIN_SHARE * len(fpts)

    if on_field:
        m = FIELD_MARGIN_M
        pts = [p for p in fpts if -m <= p[1] <= field.length_m + m and -m <= p[2] <= field.width_m + m]
        off_field = len(fpts) - len(pts)
        dropped = 0
        if len(pts) < 2:
            return None
        x_min, y_min = -m, -m
        width, height = field.length_m + 2 * m, field.width_m + 2 * m
    else:
        lat0 = median(t.latitude for t in fixes)
        lon0 = median(t.longitude for t in fixes)
        m_per_deg_lon = M_PER_DEG_LAT * math.cos(math.radians(lat0))

        pts = []  # (t_s, x east m, y north m)
        for t in fixes:
            x, y = (t.longitude - lon0) * m_per_deg_lon, (t.latitude - lat0) * M_PER_DEG_LAT
            if math.hypot(x, y) <= MAX_RADIUS_M:
                pts.append((t.t_ms / 1000.0, x, y))
        dropped = len(fixes) - len(pts)
        if len(pts) < 2:
            return None

        xs = [p[1] for p in pts]
        ys = [p[2] for p in pts]
        x_min, y_min = min(xs), min(ys)
        width, height = max(xs) - x_min, max(ys) - y_min
    cell = max(BASE_CELL_M, max(width, height) / MAX_CELLS_PER_SIDE)
    cols = int(width // cell) + 1
    rows = int(height // cell) + 1

    seconds: Dict[tuple, float] = {}
    total = 0.0
    for (t_a, xa, ya), (t_b, xb, yb) in zip(pts, pts[1:]):
        dt = t_b - t_a
        if not 0 < dt <= MAX_GAP_S:
            continue
        # sample the segment every half cell; each sample gets an equal share of the time
        steps = max(1, int(math.ceil(math.hypot(xb - xa, yb - ya) / (cell / 2))))
        share = dt / steps
        for k in range(steps):
            f = (k + 0.5) / steps
            key = (min(cols - 1, int((xa + f * (xb - xa) - x_min) // cell)),
                   min(rows - 1, int((ya + f * (yb - ya) - y_min) // cell)))
            seconds[key] = seconds.get(key, 0.0) + share
        total += dt

    # touches: interpolate between the fixes on either side
    times = [p[0] for p in pts]
    placed: List[Dict[str, Any]] = []
    for e in list(events)[-MAX_EVENTS:]:
        te = e.t_ms / 1000.0
        i = bisect_left(times, te)
        if i == 0 or i >= len(pts):
            continue
        (t_a, xa, ya), (t_b, xb, yb) = pts[i - 1], pts[i]
        if t_b - t_a > EVENT_MAX_GAP_S:
            continue
        f = (te - t_a) / (t_b - t_a) if t_b > t_a else 0.0
        placed.append({"x": xa + f * (xb - xa) - x_min, "y": ya + f * (yb - ya) - y_min,
                       "name": e.event_class_name, "t_s": te})

    return {
        "cell_m": cell,
        "cols": cols,
        "rows": rows,
        "width_m": cols * cell,
        "height_m": rows * cell,
        "cells": [[c, r, round(s, 1)] for (c, r), s in sorted(seconds.items())],
        "max_s": max(seconds.values()) if seconds else 0.0,
        "total_s": total,
        "fixes": len(pts),
        "dropped": dropped,
        "events": placed,
        # the field's lines in grid metres: the field runs from (x, y) to (x + length_m, y + width_m). None = north-up map
        "field": ({"name": field.name, "length_m": field.length_m, "width_m": field.width_m,
                   "x": -x_min, "y": -y_min, "off_field": off_field} if on_field else None),
        "field_elsewhere": field.name if field is not None and not on_field else None,
    }
