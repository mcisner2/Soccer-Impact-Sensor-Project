"""Raw IMU logger: writes every raw sample the sensor streams to a plain text file, one file per session.

Used by `python server.py --real --raw-log`: Start session turns the sensor's raw stream on, Stop turns it off,
and each sample becomes one line, tab-separated:

    t_ms  seq  ax  ay  az  gx  gy  gz  temp  ax_g  ay_g  az_g  gx_dps  gy_dps  gz_dps  temp_c

The first nine columns are exactly what the sensor sent (raw counts). The rest are converted with the
firmware's scale factors (firmware/config.h): +-30 g and +-4000 dps ranges. Gyro values are NOT
bias-corrected; the raw stream is taken before calibration. Lines starting with # are comments: the header,
and a note wherever packets went missing (a Bluetooth gap).

t_ms is milliseconds since the recording started. A packet carries the time of its first sample only, so the
others are spaced at the sample rate (220 Hz, about 4.55 ms).
"""
from __future__ import annotations

from pathlib import Path
from typing import IO, Optional

from .models import RawBatch, Session

# firmware/config.h
SAMPLE_RATE_HZ = 220
ACCEL_LSB_PER_G = 1024.0
GYRO_LSB_PER_DPS = 8.2
TEMP_LSB_PER_C = 333.87
TEMP_ZERO_C = 21.0

COLUMNS = ("t_ms", "seq", "ax", "ay", "az", "gx", "gy", "gz", "temp",
           "ax_g", "ay_g", "az_g", "gx_dps", "gy_dps", "gz_dps", "temp_c")


class RawTextLogger:
    """Watches the session and appends any new raw batches to <folder>/raw_<session start>.txt."""

    def __init__(self, folder: Path) -> None:
        self.folder = Path(folder)
        self._session_id: Optional[int] = None
        self._written = 0  # raw batches of the current session already in the file
        self._last_seq: Optional[int] = None
        self._file: Optional[IO[str]] = None
        self.path: Optional[Path] = None

    def update(self, session: Session) -> None:
        """Call whenever the session changes. Cheap when there is nothing new."""
        if id(session) != self._session_id:
            self.close()  # a new session (Start pressed again): the next raw data goes to a new file
            self._session_id = id(session)
            self._written = 0
            self._last_seq = None

        batches = session.raw_batches
        if len(batches) <= self._written:
            return
        if self._file is None:
            self._open(session)
        assert self._file is not None
        for batch in batches[self._written:]:
            self._write_batch(batch)
        self._written = len(batches)
        self._file.flush()  # a crash or a pulled plug loses at most the batch in flight

    def close(self) -> None:
        if self._file is not None:
            self._file.close()
            self._file = None

    def _open(self, session: Session) -> None:
        self.folder.mkdir(parents=True, exist_ok=True)
        stem = "raw_" + session.started_at.strftime("%Y%m%d_%H%M%S")
        path = self.folder / f"{stem}.txt"
        n = 2
        while path.exists():  # two sessions started in the same second
            path = self.folder / f"{stem}_{n}.txt"
            n += 1
        self.path = path
        self._file = path.open("w", encoding="utf-8")
        self._file.write(f"# raw IMU samples, session started {session.started_at.isoformat(timespec='seconds')}\n")
        self._file.write(f"# {SAMPLE_RATE_HZ} Hz; accel {ACCEL_LSB_PER_G:g} LSB/g, gyro {GYRO_LSB_PER_DPS:g} LSB/dps, "
                         f"temp {TEMP_LSB_PER_C:g} LSB/C + {TEMP_ZERO_C:g} C; gyro not bias-corrected\n")
        self._file.write("\t".join(COLUMNS) + "\n")

    def _write_batch(self, batch: RawBatch) -> None:
        assert self._file is not None
        if self._last_seq is not None:
            missed = (batch.sequence_number - self._last_seq - 1) % 65536
            if missed:
                self._file.write(f"# gap: {missed} packet(s) missing before seq {batch.sequence_number}\n")
        self._last_seq = batch.sequence_number

        step_ms = 1000.0 / SAMPLE_RATE_HZ
        for i, s in enumerate(batch.samples):
            t = batch.t_ms + i * step_ms
            self._file.write(
                f"{t:.1f}\t{batch.sequence_number}\t{s.ax}\t{s.ay}\t{s.az}\t{s.gx}\t{s.gy}\t{s.gz}\t{s.temp}\t"
                f"{s.ax / ACCEL_LSB_PER_G:.4f}\t{s.ay / ACCEL_LSB_PER_G:.4f}\t{s.az / ACCEL_LSB_PER_G:.4f}\t"
                f"{s.gx / GYRO_LSB_PER_DPS:.2f}\t{s.gy / GYRO_LSB_PER_DPS:.2f}\t{s.gz / GYRO_LSB_PER_DPS:.2f}\t"
                f"{s.temp / TEMP_LSB_PER_C + TEMP_ZERO_C:.2f}\n")
