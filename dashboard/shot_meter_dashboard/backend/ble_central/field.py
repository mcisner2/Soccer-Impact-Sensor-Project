"""The pitch a session is played on, from its four corner coordinates, for drawing the field under the GPS heatmap.

The corners can be given in any order (field.json, "corners": [[lat, lon], ...]). They are put in order around their
centre, and the rectangle that fits them best is used: length = mean of the two longer sides, width = mean of the two
shorter ones, direction = the long sides' mean direction. Positions are then turned into field metres:
x along the length (0 to length_m), y across it (0 to width_m), whichever way the pitch faces.

Corner coordinates from a map are good to a few metres (0.1" of arc is 3 m), about as good as the GPS itself.
"""
from __future__ import annotations

import json
import math
from dataclasses import dataclass
from pathlib import Path
from typing import List, Optional, Sequence, Tuple

M_PER_DEG_LAT = 111_320.0


@dataclass(frozen=True)
class Field:
    name: str
    lat0: float          # centre
    lon0: float
    length_m: float
    width_m: float
    ux: float            # unit vector along the length, in (east, north) metres
    uy: float

    @staticmethod
    def from_corners(name: str, corners: Sequence[Tuple[float, float]]) -> "Field":
        if len(corners) != 4:
            raise ValueError("a field needs exactly 4 corners")
        lat0 = sum(c[0] for c in corners) / 4
        lon0 = sum(c[1] for c in corners) / 4
        m_lon = M_PER_DEG_LAT * math.cos(math.radians(lat0))
        pts = [((lon - lon0) * m_lon, (lat - lat0) * M_PER_DEG_LAT) for lat, lon in corners]
        pts.sort(key=lambda p: math.atan2(p[1], p[0]))  # in order around the centre
        edges = [(pts[(i + 1) % 4][0] - pts[i][0], pts[(i + 1) % 4][1] - pts[i][1]) for i in range(4)]
        lens = [math.hypot(*e) for e in edges]
        # sides 0 and 2 face each other, as do 1 and 3; the pair with the longer mean is the length
        long_pair = (0, 2) if lens[0] + lens[2] >= lens[1] + lens[3] else (1, 3)
        short_pair = (1, 3) if long_pair == (0, 2) else (0, 2)
        a, b = edges[long_pair[0]], edges[long_pair[1]]
        dx, dy = a[0] - b[0], a[1] - b[1]  # opposite sides run opposite ways around the loop
        norm = math.hypot(dx, dy)
        if norm == 0 or min(lens) < 1.0:
            raise ValueError("corners do not make a field")
        length = (lens[long_pair[0]] + lens[long_pair[1]]) / 2
        width = (lens[short_pair[0]] + lens[short_pair[1]]) / 2
        return Field(name, lat0, lon0, length, width, dx / norm, dy / norm)

    def to_field(self, lat: float, lon: float) -> Tuple[float, float]:
        """(x along the length, y across) in metres, the field running from (0, 0) to (length_m, width_m)."""
        e = (lon - self.lon0) * M_PER_DEG_LAT * math.cos(math.radians(self.lat0))
        n = (lat - self.lat0) * M_PER_DEG_LAT
        x = e * self.ux + n * self.uy
        y = -e * self.uy + n * self.ux
        return x + self.length_m / 2, y + self.width_m / 2


def load_field(path: Path) -> Optional[Field]:
    """The field in a JSON file: {"name": "...", "corners": [[lat, lon], [lat, lon], [lat, lon], [lat, lon]]}."""
    data = json.loads(Path(path).read_text())
    corners: List[Tuple[float, float]] = [(float(c[0]), float(c[1])) for c in data["corners"]]
    return Field.from_corners(str(data.get("name", "Field")), corners)


_active: Optional[Field] = None


def set_active_field(field: Optional[Field]) -> None:
    """The field drawn under the heatmap (server.py sets it at start-up from field.json); None = plain north-up map."""
    global _active
    _active = field


def active_field() -> Optional[Field]:
    return _active
