# Soccer Impact Sensor: Interface Specification

**Project:** CSE 40522 Capstone, Group 3
**Author:** Edward Hawkson (peak detection, calibration, interface spec)
**Status:** DRAFT v0.2 for team review. Updated 11/23/26 to match the team firmware and the C++ calibration and peak-detector modules. Every value that changed from v0.1 is listed in §13.
**Hardware basis:** Group 3 BOM (09/23/26): ESP32-S3 Feather (Adafruit 5323), ICM-20649 IMU (Adafruit 4464, I2C via STEMMA QT), Ultimate GPS Breakout / MTK3339 (Adafruit 746, UART), 4x AAA NiMH pack with ADC voltage divider.

Items marked **[OPEN]** need a team decision. Items marked **[ASSUMPTION]** are values we chose that must be confirmed with real hardware data. Every [ASSUMPTION] number lives in the firmware's `config.h`.

---

## 1. Purpose and scope

This document defines the data contracts between the firmware modules and between the device and the dashboard, so teammates can build their parts in parallel.

Pipeline:

```
ICM-20649 (I2C) ─┐
                 ├─> Sensor Drivers ─> Calibration ─> Peak Detector ─> Event/Telemetry Encoder ─> BLE ─> Dashboard
MTK3339 (UART) ──┘                          ^                                                          |
Battery ADC ─────────────────────────────────┴──────────── Session Controller <──── Control commands ───┘
```

Out of scope for v0.2: dashboard UI design, enclosure design, and event classes beyond kick / hard impact (pass vs. shot vs. cross is a later refinement of the classifier, see §11).

## 2. Conventions

| Item | Convention |
|---|---|
| Byte order | Little-endian for all BLE packets |
| Time | `t_ms`: milliseconds since session start, `uint32` (rolls over after ~49 days, not a concern) |
| Acceleration | g (1 g = 9.80665 m/s²) in firmware structs; transmitted as centi-g (`int16`/`uint16`, 0.01 g resolution) |
| Angular rate | degrees per second (dps) |
| Temperature | °C in firmware; transmitted as deci-°C (`int16`) |
| Position | WGS-84 latitude/longitude as `int32` degrees × 1e-7 |
| Speed / distance | m/s in firmware; transmitted as cm/s (`uint16`) and meters (`uint32`) |
| Sensor axes | ICM-20649 native axes. **[OPEN]** Mounting orientation behind the shin guard must be fixed and documented (which axis points up the shin) before data collection |
| Dynamic acceleration | `abs(‖a‖ − 1 g)`, orientation-independent, used for peak detection |
| Code | The firmware is C++. Spec names below (`imu_sample_t`, `cal_result_t`, `event_t`) correspond to `ImuSample`, `CalResult` and `DetectedEvent` in the code |

## 3. Hardware interfaces

### 3.1 IMU (ICM-20649)

| Parameter | Value | Source |
|---|---|---|
| Bus | I2C, 400 kHz fast mode, via STEMMA QT (SDA GPIO3, SCL GPIO4) | Datasheet §6.2; `config.h` |
| Port power | The STEMMA QT port is powered through GPIO7 (`I2C_POWER`), so firmware must drive it HIGH before IMU init. **[OPEN]** The team sketch does not do this yet. On the 11/2 bench run the IMU was only detected (`I2C begin Failed` before) after the sketch drove GPIO7 high | Board pin map; bench observation |
| Address | 0x68 (default; 0x69 if the AD0 jumper is set) | Adafruit guide; `config.h` |
| Supply / logic | 1.71–3.6 V (Feather 3.3 V) | Datasheet §3.3 |
| Accel range | ±30 g (ACCEL_FS_SEL = 3), 1024 LSB/g | Datasheet Table 2 |
| Gyro range | ±4000 dps (GYRO_FS_SEL = 3), 8.2 LSB/dps **[OPEN]**: ±2000 dps has better resolution and may still cover kicks; decide after first field data | Datasheet Table 1 |
| Output data rate | 220 Hz gyro and 225 Hz accel **[ASSUMPTION]**. The chip's rates are gyro 1100/(1+div) Hz and accel 1125/(1+div) Hz, so it cannot produce exactly 200 Hz; divisor 4 gives 220/225 Hz. If real data shows impact pulses under ~10 ms are being missed, raise the rate | `config.h`; Adafruit_ICM20X notes |
| Bandwidth / filter | Digital low-pass **not configured yet** (chip default) **[OPEN]**. The gyro stillness limit in §5.1 depends on it | n/a |
| Read method | **Currently polling**: 14 bytes from register 0x2D (accel, gyro, temperature) once per sample period. The registers hold only the newest sample, so a late read loses samples; these are counted (`imu missed` in the serial status line). **[OPEN]** The target remains a FIFO burst read triggered by INT1 (GPIO12 is reserved for it). This is the biggest risk to catching short impacts | `icm20649Imu.cpp`; Datasheet §4.15 |
| Clock | CLKSEL = 1 (auto PLL), required for full gyro performance | Datasheet §8.1 |

### 3.2 GPS (MTK3339)

| Parameter | Value | Source |
|---|---|---|
| Bus | UART on Serial1 (RX GPIO38, TX GPIO39), 3.3 V logic | Adafruit product page; `pins.h` |
| Baud rate | The module wakes at 9600; firmware switches it to 57600 **[ASSUMPTION]** | `config.h` |
| Update rate | **5 Hz.** Per the team's firmware notes (quoting Adafruit_GPS, not yet checked against Adafruit's page), the MTK3339 computes at most 5 fixes per second and SBAS/WAAS only works at 1 Hz, so v0.1's "10 Hz with WAAS" cannot both happen. **[OPEN]** team decision: 1 Hz with WAAS, or 5 Hz without | `config.h` |
| NMEA sentences | RMC + GGA only (PMTK314) | `gpsModule.cpp` |
| Augmentation | WAAS/SBAS is only turned on at the 1 Hz setting | `gpsModule.cpp` |
| Backup power | CR1220 coin cell for RTC (needed for warm starts) **[OPEN]**: not on the current BOM, recommend adding | Adafruit guide |
| Enable pin | GPIO10, driven by firmware to power-gate the module | `pins.h` |
| Sync | PPS output is wired to GPIO11 but **not used yet**; see §9 | `pins.h` |

### 3.3 Battery monitor

The firmware assumes a divider of 200 kΩ (two 100 kΩ in series) over 100 kΩ with a 0.1 µF filter capacitor, so the ADC pin (GPIO8, A5) sees one third of the pack voltage (ratio 3.0). v0.1 assumed 100 kΩ / 100 kΩ (ratio 2.0). **[OPEN]** Confirm which divider is actually built; the BOM lists 100 kΩ resistors.

| Parameter | Value |
|---|---|
| Pack | 4 × NiMH AAA in series, 4.8 V nominal (≈5.8 V freshly charged) |
| Reported quantity | `battery_mv` = divider ratio × measured ADC voltage × a calibration factor (set from one multimeter reading), averaged over 16 reads |
| Low-battery warning | ≤ 4400 mV **[ASSUMPTION]**. It clears only after the pack recovers 100 mV, and a level changes only after 3 reads in a row |
| Critical / shutdown | ≤ 4000 mV **[ASSUMPTION]** (≈1.0 V/cell) |
| Percentage | A straight line from 4000 mV (0%) to 5600 mV (100%). Rough on purpose |

An earlier handoff used 4600 / 4400 mV for warning / critical. **[OPEN]** the team still needs to pick one set. NiMH voltage is flat for most of the discharge curve, so voltage alone is a poor remaining-capacity indicator. The bench discharge curve planned for the battery-safety standard will set these thresholds properly. The firmware has mock switches for the IMU, battery and GPS (`USE_MOCK_*` in `config.h`) for testing without hardware.

## 4. Data structures (firmware)

```c
typedef struct {            // one IMU sample after unit conversion (ImuSample in the code)
    uint32_t t_ms;          // ms since session start
    float    acc_g[3];      // g, native axes, calibration NOT applied
    float    gyro_dps[3];   // dps, native axes, calibration NOT applied
    float    temp_c;        // die temperature
} imu_sample_t;

typedef struct {            // result of the calibration routine (CalResult in the code)
    bool     ok;
    uint8_t  error_code;    // see §8
    float    gyro_bias_dps[3];
    float    gravity_g[3];  // mean at-rest accel vector
    float    temp_at_cal_c;
    float    gyro_std_dps[3];   // spread over the window, what the stillness limits compare against
    float    accel_mag_std_g;
} cal_result_t;             // measured values are filled in even when a check fails

typedef struct {            // the "detected event" data contract (DetectedEvent in the code)
    uint16_t seq;           // increments per event, wraps at 65535 (added by the BLE layer)
    uint32_t t_ms;          // time of accel peak
    uint8_t  event_class;   // 0=UNKNOWN 1=KICK 2=HARD_IMPACT 3=PASS 4=TRAP
    float    peak_accel_g;  // peak dynamic acceleration
    float    peak_gyro_dps; // peak |gyro| in window around the peak
    float    confidence;    // 0 to 1 in code; sent as 0-100
    float    threshold_g;   // threshold in force at the peak (code only, not transmitted)
    uint8_t  flags;         // bit0 = calibration stale, bit1 = GPS degraded (BLE layer)
    // optional raw snippet: ±150 ms of |a| and |gyro| for dashboard review [OPEN]
} event_t;

typedef struct {            // GPS fix
    uint32_t t_ms;
    double   lat_deg, lon_deg;
    float    speed_mps;
    uint8_t  fix_quality;   // GGA quality: 0 none, 1 GPS, 2 DGPS/WAAS
    uint8_t  satellites;
    float    hdop;
} gps_fix_t;
```

## 5. Module interfaces (firmware API)

### 5.1 Calibration module

```cpp
namespace calibration {
    void start();                                      // begin stand-still calibration (non-blocking)
    void feed(const ImuSample& sample);                // once per RAW sample while collecting
    CalState state();                                  // idle | collecting | done | failed
    CalResult result();                                // valid when done or failed
    void apply(const ImuSample& in, ImuSample& out);   // subtracts gyro bias, passes accel through;
                                                       // returns the sample unchanged until a calibration has succeeded
    bool needsRefresh(float tempNowC);                 // true if |temp_now - temp_at_cal| > 5 °C
    void opportunisticUpdate(const ImuSample& s);      // call every RAW sample while recording; blends a new bias
                                                       // estimate only after 2 s of stillness
}
```

**Behavior** (matches `calibrate()` in `peak_detection_prototype.py`; thresholds live in `config.h`):

- Collects `calSeconds` = 4 s of samples, then runs these checks in order and reports the first that fails:
  1. `NOT_STILL_ACCEL` (0x01): mean `‖a‖` is not within 1 g ± 0.10 g, or its standard deviation exceeds 0.10 g (0.05 g before 11/23).
  2. `NOT_STILL_GYRO` (0x02): gyro standard deviation on any axis exceeds 5 dps (0.5 dps, then 1.5 dps on 11/23). In the 11/16 session none of 414 four-second windows passed 0.5 dps and the quietest measured 0.53 dps, so that limit sat on the noise floor. The detector's gyro gates are 250 and 400 dps, so a bias error of a few dps does not matter to it, and nothing else uses the bias yet. The mid-session re-zero keeps the strict 0.05 g and 0.5 dps limits.
  3. `GYRO_BIAS_OUT_OF_RANGE` (0x03): any bias axis exceeds ±5 dps, the datasheet's initial-offset tolerance.
  4. `GRAVITY_OUT_OF_RANGE` (0x04): the mean accel vector is off 1 g by more than 0.15 g. After check 1 this can never fail on its own, so it is effectively redundant.
- All thresholds are **[ASSUMPTION]** until tested on hardware. **[OPEN]** The 0.10 g mean tolerance may be too tight: the datasheet allows ±65 mg of initial accelerometer offset per axis. The new 5 dps and 0.10 g limits come from a session where the player was not trying to stand still, not from calibration attempts. Print the measured spread on every failed attempt and retune from those.
- **Known limitation:** the stillness check looks at `‖a‖`, so a purely sideways shake of up to ~0.5 g still passes the accel check. A real hand shake also rotates the sensor, which the gyro check catches.
- Calibration is **recomputed every session**. Results are logged (bias, temperature, timestamp) but not reused, so the multi-day drift test can compare sessions.
- The session controller retries up to 3 times, with a 1 s pause between attempts, then blocks the session and reports `ERR_CAL_FAILED` (0x10).
- `opportunisticUpdate` never changes anything during motion. After 2 s of continuous stillness it blends 25% of the new estimate into the bias, and ignores a window whose bias jumps more than 1 dps, which is more likely slow rotation than drift.

### 5.2 Peak detector

```cpp
class Detector {
public:
    explicit Detector(const DetectorParams& p = DetectorParams::fromConfig());
    void feed(const ImuSample& calibrated);   // one calibrated sample at a time, only while recording
    bool popEvent(DetectedEvent& out);        // true while events are waiting
    void flush();                             // end of session: decide what is still pending
    void reset();                             // new session
};
```

The detector is streaming and uses fixed memory (about 15 KB, no heap). It is the C++ port of `detect_events()` in the prototype, and on 58 test cases (random sessions at 200 and 220 Hz, noisy sessions, back-to-back and weak-kick stress tests, and hand-built edge cases) it produces the same events as the Python.

- **Threshold:** a ring buffer holds `BASELINE_WINDOW_S` of dynamic-acceleration values. Once per `BASELINE_HOP_S` the threshold is set to `max(MIN_PEAK_G, median + K_MAD × 1.4826 × MAD)` of the window **before** that block. The first second uses `MIN_PEAK_G`.
- **Peaks:** local maxima at or above the threshold. A flat top counts once, at its middle sample; the first and last sample of a session never count.
- **Refractory rule:** among peaks closer together than `REFRACTORY_S`, the tallest wins and removes its close neighbours, then the next tallest still standing does the same. This is not first-come: a taller peak that arrives later replaces an earlier one.
- **Latency:** because of the rule above, an event cannot be decided sooner than one refractory period after its peak, so events arrive about **1250 ms** after the impact (v0.1 said 50 ms; 150 ms until 11/23, 700 ms until 11/29). The event's `t_ms` is still the time of the peak. `flush()` decides immediately at session end.
- **Classification (changed 11/23):** peak height decides KICK versus PASS, and the gyro only says whether there was a swing. The gyro value is the largest `‖gyro‖` from 150 ms before to 50 ms after the peak.

| Peak height | Gyro ≥ 400 dps | 250 ≤ gyro < 400 dps | Gyro < 250 dps |
|---|---|---|---|
| ≥ `KICK_MIN_PEAK_G` (8.5 g) | KICK | PASS | HARD_IMPACT |
| `MIN_PEAK_G` (5 g) to < 8.5 g | PASS | PASS | HARD_IMPACT |
| `SOFT_MIN_PEAK_G` (3.5 g) to < 5 g | PASS | PASS | TRAP |
| < `SOFT_MIN_PEAK_G` | no event | no event | no event |

  Why: in 112 labeled events from the 11/22 field runs (two sessions, probably one kicker), peak g separated kicks from passes (medians 13.6 g and 5.8 g) and the gyro did not. The fastest swings were soft passes. The old gyro-only rule (gate 650 dps in run 1, 600 dps in run 2) was right on 60% of those events. The new rule scores 82% on the same events, which is in-sample and uses two numbers per event, not full waveforms. The best peak-g limit moved between runs (7.0 g and 8.8 g), so 8.5 g is not settled. `CLASSIFY_PASS_TRAP = false` restores the v0.1 rule (KICK if gyro ≥ 650 dps, otherwise HARD_IMPACT; `KICK_GYRO_DPS` applies only there). Soft peaks (below 5 g) are ignored during the first second, before the first baseline exists. Confidence is 0.5 × (peak ÷ reference − 1), where the reference is the threshold (or `MIN_PEAK_G` for peaks of 5 g and above), plus a class term: for KICK 0.5 × (peak ÷ 8.5 − 1), for PASS 0.5 × (gyro ÷ 250 − 1), limited to 0 to 1.
- **Overflow:** up to 16 events wait in a queue; if nothing drains it, extra events are dropped and counted. A run of more than 16 peaks, or one lasting more than ~1.5 s (vibration, saturation), is decided early and counted.

### 5.3 Default detector parameters

These come from synthetic data, so **treat them as starting points to retune on real kicks**. They are in `config.h`.

| Parameter | Default | v0.1 | Meaning |
|---|---|---|---|
| `BASELINE_WINDOW_S` | 5.0 | 5.0 | Trailing window for baseline stats |
| `BASELINE_HOP_S` | 1.0 | 1.0 | Threshold refresh interval |
| `K_MAD` | 8.0 | 8.0 | Threshold = median + K × scaled MAD |
| `MIN_PEAK_G` | 5.0 | 5.0 | Absolute floor on threshold |
| `REFRACTORY_S` | 0.70 | 0.30 | Peaks closer than this: only the tallest is kept. Widened from 0.15 on 11/23 after double counts 0.42 to 0.58 s apart in the 11/22 field runs |
| `KICK_GYRO_DPS` | 650 | 500 | Gyro peak required for KICK in the v0.1 rule only (`CLASSIFY_PASS_TRAP` false) |
| `KICK_MIN_PEAK_G` | 8.5 | n/a | Peak at or above this, with a real swing, = KICK **[ASSUMPTION]** |
| `KICK_MIN_GYRO_DPS` | 400 | n/a | Lowest swing that still counts as a kick (weakest labeled kick: 380 dps) **[ASSUMPTION]** |
| `USE_IMPACT_ANGLE` | true | n/a | A KICK also needs a head-on impact; false = peak g and gyro only **[ASSUMPTION]** |
| `KICK_MAX_ANGLE_DEG` | 27° | n/a | Largest impact angle from the forward (z) axis towards the side (x) axis that still counts as a kick **[ASSUMPTION]** |
| `KEEP_TRAPS` | true | n/a | A trap-like peak survives a stronger neighbour at least `TRAP_KEEP_MIN_GAP_MS` away **[ASSUMPTION]** |
| `TRAP_KEEP_MIN_GAP_MS` | 600 | n/a | Closer than this a trap-like bump still merges into the stronger peak **[ASSUMPTION]** |
| `USE_KICK_SCORE` | true | n/a | KICK vs PASS for a strong swinging hit by the weighted kick score below, instead of peak g + impact angle **[ASSUMPTION]** |
| `SCORE_W_*`, `SCORE_BIAS` | peak +0.4268, fwd +0.4470, side −0.5026, gx +0.0077, gy −0.0099, gz −0.0071, bias −3.566 | n/a | Logistic regression on 147 labeled touches, one player (11/29) **[ASSUMPTION]** |
| `SCORE_CUTOFF` | 1.0 | n/a | KICK when the score is above this. 0 = the fit's own boundary; 1.0 since 11/30 for a second player (see below) **[ASSUMPTION]** |
| `USE_STILL_LEG_RULE` | true | n/a | Leg nearly still at contact (mean gyro under `STILL_LEG_MAX_DPS` 260 over 14 ms): HARD_IMPACT if it rings afterwards (RMS dynamic accel over 1.2 g, 23 to 205 ms after, 5 g or more) or follows 30 ms+ of free fall (under 0.4 g, within 500 ms), otherwise TRAP **[ASSUMPTION]** |
| `KEEP_TRAPS_STILL_LEG` | true | n/a | Keep-traps also protects soft peaks with a still leg at contact, if at least 1.0 s from the stronger peak **[ASSUMPTION]** |
| `USE_STRIDE_FILTER` | true | n/a | Running-step filter: a hit in a stride rhythm (another hit ≥ 3.5 g 0.45 to 1.1 s away and a second within 2.2 s; peaks within 0.3 s are one hit) whose push runs mostly along the shin (y) or with the leg still at contact is a footstep and is not reported **[ASSUMPTION]** |
| `CLASSIFY_PASS_TRAP` | true | n/a | false = only KICK and HARD_IMPACT, as in v0.1 |
| `PASS_GYRO_DPS` | 250 | n/a | A swing at least this fast. Below it, a contact is HARD_IMPACT (5 g and up) or TRAP (soft) **[ASSUMPTION]** |
| `SOFT_MIN_PEAK_G` | 3.5 | n/a | Floor for soft contacts. 5.0 turns the soft class off. Was 5.0 until 11/23 **[ASSUMPTION]** |

Refractory 0.70 s (11/23): in the 11/22 field logs the gaps between consecutive events were 0.42, 0.43, 0.56 and 0.58 s (all four were a weak ringing peak next to a real hit) and then nothing until 1.08 s, so 0.70 s merges those four and keeps every other event. The cost: two real hits less than 0.7 s apart count once, and an event is reported about 0.7 s late. Gaps of 1.1 to 2.0 s that also looked like double counts are NOT merged; those are more likely mislabeled or separate touches.

Impact angle (11/29): with raw logging on, the 11/29 session (36 labeled touches, one player) showed why peak g alone fails: passes reached 13.4 g and kicks started at 11.2 g, so 13 of 22 passes came out as KICK. The direction of the impact separates them. Take the accelerometer vector averaged over ±10 ms around the peak, subtract the mean over 270 to 95 ms before it (gravity plus the slow part of the swing), and measure the angle atan2(|x|, |z|): kicks were 1.6° to 25.2° (laces hit the shin head-on), passes above 8.5 g were 29.1° to 55.2° (inside of the foot, from the side). The firmware detector, replayed on that raw log (`firmware/tests/replay_raw_log.cpp`), went from 22 to 35 of 36 correct; the one miss is a trap merged into a kick by the 1.25 s refractory period. In-sample, one session, a 4° gap between the classes. It depends on the board's rotation inside the shin guard; the left or right leg does not matter (the sign of x is ignored). The angle is printed on the Serial Monitor for every event, not sent over BLE.

Refractory 1.25 s (11/29): in the second 11/29 live test, 3 of 11 events were plants or general movement, and two of them sat 1.05 s before a pass and 0.73 s after a kick, just outside 0.70 s. 1.25 s absorbs both into the real touch. Replaying peak g and gyro only: the 11/22 runs go from 89 of 108 surviving events correct to 89 of 106 (the two extra merges, R1K 30.8 s and R2K 63.7 s, were both flagged wrong and look like double counts), the 11/29 test goes from 8 of 11 to 8 of 9. The cost: two real touches less than 1.25 s apart (a trap then a pass, quick one-twos) count once as the taller one, and every event arrives about 1.25 s late. The detector's history buffer went from 512 to 1024 samples, because a cluster is force-decided once it is historySamples − gyroBefore − refractory samples old, which at 512 samples was under 1 s and would have kept 1.0 to 1.25 s pairs apart.

Keep traps (11/29): all 3 traps in the 11/29 raw-logged sessions came 0.74 to 0.86 s after a kick (the ball coming back), and the 1.25 s refractory period merged them into the kick. With `KEEP_TRAPS` on, a peak that would be a TRAP (under 5 g, gyro under 250 dps) is not removed by a stronger neighbour at least `TRAP_KEEP_MIN_GAP_MS` (600 ms) away; closer bumps (pre-contact, ringing) still merge, plants with a swing still merge (the two 11/29 plants had 289 and 291 dps), and trap-like peaks still merge with each other. A peak already decided is never removed by a later, smaller one, so a kept trap cannot take out the kick that spared it. Replayed through the firmware: session 3 goes to 36 of 36, session 4 to 48 of 53, all 3 traps kept, no extra events. Evidence: 3 traps and 2 plants **[ASSUMPTION]**.

Kick score (11/30): the impact angle failed when the player kicked a little differently (session 8: kicks at 26° to 55°, 6 of 12 touches right) and when the shin guard turned (session 7). Over sessions 3 to 8 (147 labeled kicks and passes, one player) 19 features were measured around each touch and every rule was tested leave-one-session-out (tuned on five sessions, scored on the sixth). A logistic score on six of them got 139 of 147 (95%), against 122 (83%) for peak g + angle and 105 (71%) for peak g alone: `score = −3.566 + 0.4268·peak + 0.4470·|fwd| − 0.5026·|side| + 0.0077·gx − 0.0099·gy − 0.0071·gz`, KICK when above 0. `fwd`/`side` are the impact accel along z/x with gravity removed (as for the angle); `gx`/`gy`/`gz` are the largest |gyro| per board axis from 150 to 10 ms before contact. The strongest terms are `gy` (twist around the shin: an inside-foot pass turns the leg outward) and peak g; every weight kept its sign in all six leave-one-out fits. `gy` is the only term that a guard turning around the shin cannot change. Replayed through the firmware: 146 of 153 labeled events (in-sample). About 25 rules were compared, so expect a few points below 95% on new sessions; one player only. The 11/22 field data came from a different player and has no raw logs, so it was not used. Second player (11/30): an early raw recording of a different player (run2, older logger, converted) has 6 passes and 5 kicks the tester is sure of. At cutoff 0 the score got all 5 kicks but only 3 of 6 passes: this player's passes hit head-on and scored up to 0.88, their kicks 2.1 to 5.3. The cutoff (`SCORE_CUTOFF`) was raised to 1.0, which gets all 11 and costs the 11/29 player 2 of 147 (137/147 held out per session; 143/153 labeled events replayed). The cutoff was chosen after seeing those passes, so it is not yet tested; players differ, and a per-player warm-up should set it.

Still-leg rule (12/02): in the 12/02 sessions traps and hard impacts (mostly hops, jumps and stomps) were misread as PASS or KICK. Both have the leg nearly still at the moment of contact, which no pass or kick did (slowest of 175 at contact: 269 dps; the HARD_IMPACT test used a gyro window running 50 ms past contact, where a knocked shin already rotates). Vibration after contact splits them: stomps and landings ring at 1.5 to 2.6 g RMS, traps at 0.15 to 0.9. Jump landings also follow 36 to 191 ms of free fall, which no pass or kick had. Replayed through the firmware on the nine labeled raw logs (201 events): traps 6/12 -> 12/12, hard impacts 0/9 -> 7/9, kicks 86/92 and passes 83/85 unchanged. The 260 dps limit is set below a soft pass at 269 dps (300 would catch one more stomp but cost that pass). Keep-traps by still leg recovered one marked trap merged 1.1 s after a kick; at 600 ms it also kept 4 false traps 0.6 to 0.8 s after kicks (the kicking foot landing), hence its 1.0 s gap. In-sample, small counts (12 traps, 9 hard impacts), no running data yet. Since 12/02 (evening) the jump rule also applies below 5 g (a 4.2 g landing after 191 ms in the air was missed). Soft-touch candidates (still-leg touches from 1.8 g up to the 3.5 g floor, sent as class 5 for labeling) were tried from 12/02 to 12/05 and removed: about 3 a minute in the 12/03 kick drill, mostly footsteps and settling touches, and not useful. Nothing under the 3.5 g floor is reported. Replay of ten labeled raw logs: passes 88/90 and kicks 87/93 unchanged, traps 14/14, hard impacts 13/17, about 1.3 candidates a minute; 5 of 10 marked traps in the 12/02 evening session had a candidate just before the mark.

Running-step filter (12/11): a 7.6 min GPS test with three jogging bursts of about 20 s made 15 events, 12 of them inside the bursts (8 KICK). Jogging footstrikes are 4 to 14 g hits every 0.7 to 0.8 s, over the 3.5 g floor; about half reached the kick score and the rest came out HARD_IMPACT or TRAP. Strides differ from touches in rhythm (no labeled touch had a hard hit 0.45 to 1.1 s away plus a second within 2.2 s, except 1 kick) and in direction: the push runs along the shin (median 3.2 g, kicks 1.0 g, passes 1.4 g) with the leg slower at contact. Replay: 15 events -> 5 (12 in the bursts -> 2; kicks 9 -> 3), 23 of 29 jog hits removed; 11 labeled raw logs (174 touches) unchanged. One jog sample, no run-up kicks or repeated in-place hops recorded yet.

Why the other values (synthetic data only; the refractory figures in this paragraph are from the original 0.15 s setting): in the stress test, a 0.30 s refractory period merged kicks less than 0.35 s apart, and 0.15 s did not. With 0.15 s and 650 dps, the detector found 98.3% of kicks (737 of 750) with no false detections on 30 fresh sessions at 220 Hz, and 97.7% at 200 Hz. On the synthetic sessions the adaptive part of the threshold never exceeded the 5 g floor, so the threshold was effectively fixed at 5 g there. The adaptive part is tested against Python on noisy sessions, but it has not been exercised on real data.

**PASS and TRAP are still mostly guesses.** On the real 11/16 session (417 s, mostly standing, about 24 strong impacts, no running), the soft floor added events like this:

| Soft floor | Events in total | Added by the soft floor | Of those, TRAP |
|---|---|---|---|
| 5.0 g (off) | 24 | 0 | 0 |
| 4.0 g | 30 | 6 | 0 |
| 3.5 g | 38 | 14 | 1 |
| 3.0 g | 45 | 21 | 2 |
| 2.5 g | 54 | 30 | 4 |

Almost all the added events have a swing of 250 dps or more, so they are PASS, not TRAP. A real trap probably has a leg movement too, so "no swing" may be the wrong test for TRAP. HARD_IMPACT was rare as well (1 in that session, and none under 283 dps in the 112 labeled events). No trap or stomp recordings exist yet. On synthetic running strides a 3.5 g floor gave about 141 false PASS/TRAP events per 3-minute session, and running has not been tested on real data. Setting the floor to 5.0 turns the soft class off.

## 6. BLE interface (device ↔ dashboard)

Bluetooth LE 5.0 via NimBLE, device is the GATT peripheral, dashboard (laptop) is the central. One custom service plus the standard Battery Service. The firmware asks for an MTU of up to 247; only the central can start that exchange, so every packet below must also fit the default MTU of 23 or be sent only after the exchange.

| Item | UUID |
|---|---|
| Service `SoccerSensor` | `1d390000-dcea-4626-9762-d6dc5fedaa02` |
| `Control` | `1d390001-dcea-4626-9762-d6dc5fedaa02` |
| `Status` | `1d390002-dcea-4626-9762-d6dc5fedaa02` |
| `Event` | `1d390003-dcea-4626-9762-d6dc5fedaa02` |
| `Telemetry` | `1d390004-dcea-4626-9762-d6dc5fedaa02` |
| `RawStream` | `1d390005-dcea-4626-9762-d6dc5fedaa02` |
| Battery Service / Battery Level | `180F` / `2A19` (Bluetooth SIG standard) |

| Characteristic | Properties | Payload | Rate |
|---|---|---|---|
| `Control` | Write | Command packet (§6.1) | On demand |
| `Status` | Read, Notify | Status packet (§6.2) | 1 Hz and on state change |
| `Event` | Notify | Event packet (§6.3) | On each detected event |
| `Telemetry` | Notify | Telemetry packet (§6.4) | 1–10 Hz **[OPEN]** |
| `RawStream` | Notify | Raw IMU packet (§6.5) | 220 Hz batched, only in data-collection mode |

### 6.1 Control packet (dashboard → device)

| Byte | Field | Notes |
|---|---|---|
| 0 | `cmd` | 0x01 START_CAL, 0x02 START_SESSION, 0x03 STOP_SESSION, 0x04 RECAL, 0x05 RAW_STREAM_ON, 0x06 RAW_STREAM_OFF |
| 1 | `arg` | Reserved (0) |

START_SESSION is rejected with `ERR_NOT_CALIBRATED` unless calibration passed.

### 6.2 Status packet (device → dashboard), 16 bytes

| Offset | Type | Field |
|---|---|---|
| 0 | u8 | `pkt_type` = 0x01 |
| 1 | u8 | `state` (0 BOOT, 1 SENSOR_INIT, 2 CALIBRATING, 3 READY, 4 RECORDING, 5 STOPPED, 6 ERROR) |
| 2 | u8 | `error_code` (§8, 0 = none) |
| 3 | u8 | `flags` (bit0 cal_stale, bit1 gps_degraded, bit2 low_battery, bit3 raw_stream_on) |
| 4 | u16 | `battery_mv` |
| 6 | i16 | `temp_dc` (deci-°C) |
| 8 | u32 | `t_ms` |
| 12 | u32 | `player_load_x100`: this session's player load × 100 (sum of sample-to-sample accel change in g / 100, changes under 0.02 g ignored as noise; reset at START_SESSION). Added 12/02, so the packet is 16 bytes; parsers still accept the 12-byte packet |

The firmware sets `cal_stale` (and `WARN_CAL_STALE` when no more serious code is active) whenever `calibration::needsRefresh()` is true.

### 6.3 Event packet, 18 bytes

| Offset | Type | Field |
|---|---|---|
| 0 | u8 | `pkt_type` = 0x02 |
| 1 | u8 | `event_class` (0 UNKNOWN, 1 KICK, 2 HARD_IMPACT, 3 PASS, 4 TRAP). The dashboard must accept 3 and 4. Firmware from 12/02 to 12/05 could also send 5 (SOFT_TOUCH, since removed); the dashboard shows it as CLASS_5 |
| 2 | u16 | `seq` |
| 4 | u32 | `t_ms` |
| 8 | u16 | `peak_accel_cg` (centi-g, max 3000 for 30 g) |
| 10 | u16 | `peak_gyro_dps` |
| 12 | u8 | `confidence` (0–100) |
| 13 | u8 | `flags` |
| 14 | u8 | `impact_angle_deg`: 0–90, angle of the impact from head-on (§5.2 impact angle); 255 = not measured. Added 11/29 |
| 15 | u8 | `flight_4ms`: jump landings only, time in the air in 4 ms steps (0–1020 ms); 0 = not a jump. Jump height = g·t²/8. Added 12/02 |
| 16 | u16 | `swing_dps`: swing speed, the largest gyro magnitude from 150 to 10 ms before contact (the leg's rotation before the ball, contact and after left out); 0 = not measured (start of a session). Added 12/05, so the packet is 18 bytes; parsers still accept the 14-, 15- and 16-byte packets from older firmware |

Swing speed (12/05): the dashboard's headline number, in place of peak g. Peak g on the shin mixes the swing with the knock: the shin turns around the knee, so the sensor feels ω²·r from the swing alone (about 4 to 7 g for the 12/03 passes at 680 to 900 dps, which read 3.7 to 6.7 g), and hard kicks clip at the chip's 30 g. Replayed 12/02 sessions (labeled, firmware detector): kicks 490 to 980 dps (mean 711), passes 270 to 1020 (mean 657), traps 80 to 450, hard impacts 110 to 740. So it measures effort, not kick vs pass. It is shown in °/s, not converted to foot speed: shin rotation x 0.5 m gave about 15 mph for a 750 dps kick, two to three times under real foot speeds, because the knee's own forward speed is not measured. Peak g is still sent and used by the classifier.

The dashboard should detect dropped events from gaps in `seq`. **[OPEN]** The dashboard and firmware must use the same event names and codes; the team has not agreed a list yet.

### 6.4 Telemetry packet, 20 bytes

| Offset | Type | Field |
|---|---|---|
| 0 | u8 | `pkt_type` = 0x03 |
| 1 | u8 | `fix_quality` |
| 2 | u16 | `seq` |
| 4 | u32 | `t_ms` |
| 8 | i32 | `lat_1e7` |
| 12 | i32 | `lon_1e7` |
| 16 | u16 | `speed_cms` |
| 18 | u8 | `satellites` |
| 19 | u8 | `hdop_x10` |

Total distance, average and maximum speed, and direction changes are computed **on the dashboard** from telemetry, so the firmware stays simple. **[OPEN]** team decision.

### 6.5 Raw IMU packet (data-collection mode only)

Header, 8 bytes: `pkt_type` = 0x04 (u8), `n_samples` (u8), `seq` (u16), `t_ms` of first sample (u32). Then `n_samples` × 14 bytes: `i16 acc[3]` (raw LSB), `i16 gyro[3]` (raw LSB), `i16 temp_raw`. At most 16 samples per packet, which is what an MTU of 247 allows: (247 − 3 − 8) ÷ 14. At 220 Hz that is about 14 packets per second and 3.1 kB/s, well within BLE throughput. This mode exists so the team can capture labeled data for threshold tuning. It is not used during normal sessions.

## 7. Session state machine

```
BOOT → SENSOR_INIT → CALIBRATING → READY → RECORDING → STOPPED
            │              │                    │
            └──────────────┴────────────────────┴──> ERROR (reports code, waits for reset or RECAL)
```

- **SENSOR_INIT:** configure IMU registers, verify the chip responds, power GPS, reconfigure GPS baud/rate/sentences. If the IMU does not respond, the session reports `ERR_IMU_COMM` (0x20).
- **CALIBRATING:** starts automatically at boot and again on START_CAL or RECAL, and runs in parallel with GPS acquisition (a cold start takes about 34 s). The player stands still for 4 s, and the dashboard prompts for this. **[OPEN]** Because calibration starts at boot, it will probably fail while the device is being strapped on; the retries then run out and the device waits in ERROR for RECAL. Consider starting calibration only on START_CAL.
- **READY:** calibration passed. GPS may still be acquiring, in which case the session can start with `gps_degraded` set.
- **RECORDING:** detector and telemetry running. Opportunistic re-zero active during stillness.
- **STOPPED:** session summary available; logs retained until next START.

## 8. Error codes and failure handling

| Code | Name | Cause | Device behavior | Dashboard behavior |
|---|---|---|---|---|
| 0x01 | `NOT_STILL_ACCEL` | Motion during calibration | Retry (max 3) | Prompt "stand still" |
| 0x02 | `NOT_STILL_GYRO` | Motion during calibration | Retry (max 3) | Prompt "stand still" |
| 0x03 | `GYRO_BIAS_OUT_OF_RANGE` | Bias beyond datasheet tolerance, likely a fault | Retry, then block session | Show "sensor fault" |
| 0x04 | `GRAVITY_OUT_OF_RANGE` | Gravity magnitude wrong | Retry, then block session | Show "sensor fault" |
| 0x10 | `ERR_CAL_FAILED` | 3 failed attempts | Block session, stay in ERROR | Offer RECAL |
| 0x11 | `ERR_NOT_CALIBRATED` | START_SESSION before cal | Reject command | Prompt calibration |
| 0x12 | `ERR_BAD_STATE` | Command not allowed in the current state. **Proposed addition**, already in the firmware | Reject command | Show message |
| 0x20 | `ERR_IMU_COMM` | I2C failure or chip not responding | Retry init; if mid-session, flag and keep GPS logging | Show warning, mark data gap |
| 0x21 | `ERR_IMU_FIFO_OVERFLOW` | Missed samples. Not applicable until the FIFO driver exists; the polling driver counts missed samples instead | Reset FIFO, log gap, continue | Mark gap in timeline |
| 0x30 | `WARN_GPS_NO_FIX` | No fix after 90 s | Set `gps_degraded`, continue IMU-only | Mark distance/speed low-confidence |
| 0x31 | `WARN_GPS_POOR_ACCURACY` | HDOP above 2.0 (static scatter over 3 m is still to be measured) | Set `gps_degraded` | Same |
| 0x40 | `WARN_CAL_STALE` | Die temp moved > 5 °C from cal temp | Set `cal_stale`, recal at next stillness | Show hint |
| 0x50 | `WARN_LOW_BATTERY` | ≤ 4400 mV | Set `low_battery` | Show warning |
| 0x51 | `ERR_BATTERY_CRITICAL` | ≤ 4000 mV | Flush logs, stop session, shut down after 2 s | Show "session ended, battery" |
| 0x60 | `WARN_NO_EVENTS` | No events for 10 min while moving | Set flag only | Show hint: check mounting |

BLE disconnect mid-session: the device keeps recording. Events and telemetry are buffered in RAM (ring buffer) and replayed on reconnect. **[OPEN]** buffer depth (suggest ≥ 10 minutes of events, and telemetry decimated to 1 Hz while disconnected). In the current firmware, an event is dropped if a BLE send fails.

## 9. Timing and synchronization

- IMU timestamps come from a 64-bit microsecond timer, back-computed per sample from the sample period when the samples are read. They are never stamped at BLE send time.
- GPS: the PPS pin is wired but not used yet, and telemetry `t_ms` currently comes from the ESP32 clock. Planned: use the PPS interrupt to anchor the ESP32 timer to GPS time once per second, then convert NMEA fixes to `t_ms`. Target alignment error under 20 ms **[ASSUMPTION]**.
- The ICM-20649's internal PLL frequency varies from part to part (datasheet §4.13). **[OPEN]** Not implemented: read `TIMEBASE_CORRECTION_PLL` at init and correct the sample interval accordingly.

## 10. Verification plan

| Requirement | Test | Pass criterion | Status (11/8) |
|---|---|---|---|
| Calibration removes gyro bias | Bench: still device, compare estimated bias to 60 s of stationary mean | Within 0.1 dps **[ASSUMPTION]** | Not run. Module tested on a laptop with simulated data only |
| Calibration rejects motion | Shake device during cal | Returns `NOT_STILL_*` | Laptop test passes; on the real IMU a failed attempt (0x01) has been seen, but the deliberate shake test has not been run |
| Kick detection | Field drill with known kick count (manual tally + video) | Precision and recall ≥ 90% **[ASSUMPTION]**; final target set by the team | Field drill not run. Synthetic data only: 98.3% recall, 100% precision (30 sessions, 750 kicks, 220 Hz) |
| Multi-day drift | Same procedure on 2–3 different days | Logged bias/temperature stable, kick metrics within 5% | Not run |
| BLE reliability | 30-minute session with events | Zero sequence gaps at ≤ 10 m | Short bench test only (no drops or retries); 30-minute test not run |
| GPS accuracy | Tape-measured 20–40 m course, open pitch vs. near a structure | Report distance error % and static scatter | Not run |
| Battery warning | Bench discharge | Warning fires before shutdown threshold | Logic tested with a simulated discharge; bench discharge not run |

## 11. Open questions for the team

1. Sensor mounting orientation behind the shin guard, and which axis is "up the shin".
2. Gyro range: ±4000 dps or ±2000 dps for better resolution.
3. Should the event packet carry a raw snippet, or is metadata plus optional raw-stream mode enough?
4. Telemetry rate (1 Hz vs. 10 Hz) and where distance/speed/direction-change math lives.
5. GPS rate: 1 Hz with WAAS, or 5 Hz without (§3.2).
6. Battery divider as built (2:1 or 3:1) and which warning/critical thresholds to use (§3.3).
7. Event names and codes shared by firmware and dashboard (§6.3).
8. FIFO driver for the IMU, and the low-pass filter setting (§3.1). Both affect whether short impacts are caught.
9. Start calibration at boot, or only on START_CAL (§7).
10. Drive GPIO7 (`I2C_POWER`) high at startup so the IMU is detected (§3.1).
11. Whether to widen the `NOT_STILL_ACCEL` tolerance after measuring real calibration runs (§5.1).
12. Add a CR1220 coin cell to the BOM so GPS starts are warm.
13. PASS and TRAP are rule-based guesses (§5.2). Record real traps, stomps, plants and running to set `PASS_GYRO_DPS` and `SOFT_MIN_PEAK_G`, and to check the new `KICK_MIN_PEAK_G` on a fresh session. Shot and cross classification still need labeled data and a second-stage classifier.
14. Proposal text (§3) names the ESP32-C3, but the BOM uses the ESP32-S3 Feather; confirm the S3 is final so the standards discussion cites the right datasheet.
15. Confirm the ICM-20649 order status (listed sold out on 9/18); it is a single point of failure.

## 12. References

- ICM-20649 Datasheet, TDK InvenSense DS-000192, Rev 1.0 (preliminary; check against the newer v1.1).
- Adafruit Ultimate GPS Breakout (product 746) learn guide and specifications.
- Group 3 BOM, 09/23/26.
- Team firmware (`config.h`, `pins.h`, `packets.h`, `bleIds.h`, `icm20649Imu.cpp`, `gpsModule.cpp`, `sessionController.cpp`).
- `calibration.h/.cpp` and `detector.h/.cpp`: the C++ implementation of §5.1–5.3, with host tests.
- `peak_detection_prototype.py`: reference implementation of §5.1–5.3 logic.

## 13. Changes from v0.1

| Section | v0.1 | v0.2 | Why |
|---|---|---|---|
| §3.1 IMU rate | 200 Hz | 220 Hz gyro / 225 Hz accel | The chip cannot produce 200 Hz; firmware uses divisor 4 |
| §3.1 read method | FIFO burst read | Polling now, FIFO still the target | The FIFO driver is not written |
| §3.1 port power | not mentioned | GPIO7 must be driven high | IMU was not detected on the 11/2 bench run until it was |
| §3.2 GPS rate | 10 Hz plus WAAS | 5 Hz, WAAS only at 1 Hz | Module limit, per the team's firmware notes |
| §3.3 battery divider | 100 kΩ / 100 kΩ (2:1) | 200 kΩ / 100 kΩ (3:1) | Firmware value; built hardware to be confirmed |
| §3.3 battery detail | thresholds only | added hysteresis, confirm reads, percentage curve | Matches `config.h` |
| §4 structs | no spread fields | `gyro_std_dps`, `accel_mag_std_g`, `threshold_g`; confidence as 0 to 1 in code | New calibration and detector modules |
| §5.1 API | C-style, int status returns | C++ namespace as built, plus check order and limitation | Matches `calibration.h` |
| §5.2 detector | emit when a peak passes the threshold, 50 ms latency | tallest peak in the refractory window wins, ~1250 ms latency (150 ms before 11/23, 700 ms before 11/29), causal threshold | C++ port |
| §5.3 parameters | refractory 0.30 s, gate 500 dps | refractory 0.15 s (0.70 s from 11/23, 1.25 s from 11/29), gate 650 dps; added PASS/TRAP parameters | Grid search and stress tests on synthetic data |
| §4, §5.2, §6.3 classes | KICK, HARD_IMPACT | added PASS (3) and TRAP (4) on 11/9; on 11/23 KICK vs PASS decided by peak g (8.5 g), soft floor 3.5 g | C++ detector change; 112 labeled field events |
| §5.1 stillness limits | accel std 0.05 g, gyro std 0.5 dps | 0.10 g and 5 dps at start; re-zero keeps 0.05 g and 0.5 dps | Field report that calibration rejected small movement; 0 of 414 windows passed 0.5 dps |
| §6 UUIDs and MTU | placeholders, MTU 185 | real UUIDs, MTU up to 247 | Matches `bleIds.h` and the BLE code |
| §6.5 raw rate | 200 Hz, 2.8 kB/s | 220 Hz, 3.1 kB/s, 16 samples per packet | New sample rate |
| §7 CALIBRATING | player stands still | starts at boot, probably fails while strapping on (open) | Firmware behavior |
| §8 codes | — | added 0x12; notes on 0x04, 0x21, 0x40 | Firmware and module behavior |
| §9 timing | PPS alignment, PLL correction | both marked not implemented yet | Firmware status |
| §10 verification | no status | status column | Progress to 11/8 |
| §11 questions | 8 | 15 | New findings from firmware and bench |
