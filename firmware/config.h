// config.h
// Build switch and spec numbers. Every [ASSUMPTION] value lives here.

#pragma once
#include <stdint.h>
#include <stddef.h>

#define USE_MOCK_IMU 0      // 1 = fake data, 0 = real ICM-20649
#define USE_MOCK_BATTERY 1  // 1 = simulated discharge, 0 = read the divider on pins::batteryAdc
#define USE_MOCK_GPS 0      // 1 = fake NMEA text through the real parser, 0 = Serial1 (real MTK3339 since 12/02)

namespace config
{
    // 200 Hz (spec 3.1) isn't a rate the chip can hit: gyro runs at 1100/(1+div) Hz and accel at
    // 1125/(1+div) Hz (Adafruit_ICM20X notes). div 4 gives 220 Hz gyro, 225 Hz accel. [ASSUMPTION, check datasheet]
    constexpr uint32_t imuOdrHz = 220;
    constexpr uint8_t gyroRateDivisor = 4;
    constexpr uint16_t accelRateDivisor = 4;
    constexpr uint8_t imuI2cAddress = 0x68;  // Adafruit 4464 default
    constexpr uint32_t i2cClockHz = 400000;  // fast mode: a 14-byte read takes about 0.5 ms instead of about 2 ms
    constexpr float accelLsbPerG = 1024.0f;  // +-30 g, datasheet Table 2
    constexpr float gyroLsbPerDps = 8.2f;    // +-4000 dps, datasheet Table 1
    constexpr float tempLsbPerC = 333.87f;   // datasheet, 0 counts = 21 C
    constexpr float tempZeroC = 21.0f;

    // 256 samples = 1.28 s at 200 Hz, enough to ride out a BLE stall [ASSUMPTION, measure on hardware]
    constexpr size_t rawBufferSamples = 256;

    // Max samples pulled per drain. 64 = 320 ms of slack before timestamps go stale
    constexpr size_t drainBatchMax = 64;

    // Raw packet cap. 16 samples is what an MTU of 247 fits: (247 - 3 - 8) / 14
    constexpr size_t rawMaxSamplesPerPacket = 16;

    // Battery. Thresholds are pack voltage, spec 3.3 [ASSUMPTION] until the bench discharge curve.
    // Handoff had 4600 / 4400 instead; team still needs to pick one set.
    constexpr uint32_t batteryWarnMv = 4400;
    constexpr uint32_t batteryCriticalMv = 4000;
    constexpr uint32_t batteryHysteresisMv = 100;  // warning clears only once the pack recovers this far
    constexpr uint8_t batteryConfirmReads = 3;     // readings in a row before a level changes

    constexpr float dividerRatio = 3.0f;  // 200k (two 100k in series) over 100k: pin sees a third, so 6.0 V lands at 2.0 V, inside the accurate ADC range
    constexpr float batteryCalFactor = 1.0f;  // set from one multimeter reading: dmmMv / (adcMv * dividerRatio)
    constexpr uint8_t batteryAveragedReads = 16;  // spec 3.3 asks for at least 16

    // Percent is a straight line between these, rough on purpose: NiMH voltage is flat for most of the discharge
    constexpr uint32_t batteryEmptyMv = 4000;
    constexpr uint32_t batteryFullMv = 5600;

    // mock only: 10 mV/s reaches critical (and deep sleep) about 160 s after boot. Set 0 for long bench tests.
    constexpr uint32_t mockBatteryDrainMvPerS = 0;

    // GPS. The MTK3339 computes at most 5 fixes a second (Adafruit_GPS notes), and SBAS/WAAS only
    // works at 1 Hz. Spec 3.2 asks for 10 Hz plus WAAS, which can't both happen. [OPEN, team decision]
    constexpr uint32_t gpsFixHz = 5;            // 1 turns SBAS/WAAS on, anything faster leaves it off
    constexpr uint32_t gpsBootBaud = 9600;      // what the module wakes up at with no coin cell
    constexpr uint32_t gpsFastBaud = 57600;     // spec 3.2 [ASSUMPTION]
    constexpr uint32_t gpsProbeMs = 1500;       // how long to listen at one baud before trying the other
    constexpr uint32_t gpsCommandGapMs = 100;   // spacing between config commands so none get dropped
    constexpr uint32_t gpsNoFixTimeoutMs = 90000;  // spec 8, WARN_GPS_NO_FIX
    constexpr uint8_t gpsMaxGoodHdopX10 = 20;      // HDOP above 2.0 = degraded, spec 8 [ASSUMPTION]

    // Calibration, spec 5.1. Every number is an [ASSUMPTION] until it has been checked on the bench.
    constexpr uint32_t calSeconds = 4;              // stand-still window at the start of a session
    constexpr float calStillAccelMeanTolG = 0.10f;  // mean |a| must be within 1 g +- this
    constexpr float calStillAccelStdG = 0.10f;      // spread of |a| allowed while "still" at the start (0.05 before 11/23)
    constexpr float calStillGyroStdDps = 5.0f;      // per-axis gyro spread allowed at the start. Was 0.5, then 1.5 (11/23): 0 of 414 windows
                                                    // on 11/16 passed 0.5, and the detector's 250/400 dps gates don't need a finer bias
    constexpr float calRezeroAccelStdG = 0.05f;     // the mid-session re-zero keeps the strict limits (spec 5.1)
    constexpr float calRezeroGyroStdDps = 0.5f;
    constexpr float calGyroBiasMaxDps = 5.0f;       // datasheet initial zero-rate tolerance, a bigger bias means a fault or motion
    constexpr float calGravityTolG = 0.15f;         // |mean accel vector| must be within 1 g +- this
    constexpr float calRefreshTempDeltaC = 5.0f;    // die temp moved this far since calibration = stale (spec 5.1)
    constexpr uint32_t calRezeroStillMs = 2000;     // stillness needed before the bias is touched mid-session (spec 5.1)
    constexpr float calRezeroBlend = 0.25f;         // share of a new still-window estimate blended into the bias
    constexpr float calRezeroMaxStepDps = 1.0f;     // bigger jump than this in one blend = probably slow rotation, ignored

    // Peak detector, spec 5.2/5.3. Tuned on synthetic data only [ASSUMPTION], retune on real kicks.
    constexpr float detKMad = 8.0f;                  // threshold = median + K * 1.4826 * MAD of recent dynamic accel
    constexpr float detMinPeakG = 5.0f;              // floor under the threshold. On synthetic data the adaptive term never beats it
    constexpr uint32_t detRefractoryMs = 1250;       // peaks closer than this: only the tallest is kept. 150 -> 700 on 11/23 (11/22 double counts 0.42 to 0.58 s apart), 700 -> 1250 on 11/29 (live test: plant steps 1.05 s before and 0.73 s after a touch). Above ~1300 needs a bigger Detector::historySamples
    constexpr float detKickGyroDps = 650.0f;         // old rule only (detClassifyPassTrap false): gyro peak near the impact needed to call it a KICK
    // PASS and TRAP. Rough physical guesses [ASSUMPTION], no real pass or trap data exists yet, only the rules are tested
    constexpr bool detClassifyPassTrap = true;       // false = only KICK and HARD_IMPACT, exactly as the Python prototype
    constexpr float detSoftMinPeakG = 3.5f;          // was 5.0 until 11/23 (spec 5.3). 5.0 = same as detMinPeakG = TRAP switched off. Lower it (2.5) to see soft contacts; on the synthetic data that alone gave 140 to 230 false PASS/TRAP events per 3 min session at 3.0 to 3.5 g (running strides), still 53 at 4.0 g
    constexpr float detPassGyroDps = 250.0f;         // swing at or above this = a pass, below = a trap or a knock
    constexpr float detKickMinPeakG = 8.5f;          // swing + peak at or above this = KICK, below = PASS. 11/22 field runs: best limit was 7.0 g and 8.8 g per run [ASSUMPTION]
    constexpr float detKickMinGyroDps = 400.0f;      // slowest swing that still counts as a kick (weakest labeled kick: 380 dps) [ASSUMPTION]
    // Keep traps (11/29): in the 11/29 sessions all 3 traps came 0.74 to 0.86 s after a kick (the ball coming back) and the
    // refractory period merged them into the kick. A soft, swing-less peak (under detMinPeakG and under detPassGyroDps, i.e.
    // what would be a TRAP) is no longer removed by a stronger neighbour that is at least detTrapKeepMinGapMs away. Plants
    // after a kick still merge: in the 11/29 data they had a swing (289 and 291 dps). [ASSUMPTION] 3 traps, 2 plants.
    constexpr bool detKeepTraps = true;              // false = the refractory period removes every smaller neighbour, as before
    constexpr uint32_t detTrapKeepMinGapMs = 600;    // closer than this a trap-like bump still merges (pre-contact bumps, ringing)
    // Still-leg rule (12/02): traps and hard impacts both happen with the leg nearly still at the moment of contact, which
    // passes and kicks never do (slowest of 175: 269 dps). Vibration after contact tells them apart: a stomp or landing
    // rings through the shin (1.5 to 2.6), a trap is cushioned (0.15 to 0.9). A jump landing also follows free fall.
    // 12/02 sessions + 11/29 raw logs (199 labeled events, in-sample): traps 6/12 -> 12/12, hard impacts 0/9 -> 7/9,
    // passes and kicks unchanged. Most hard impacts were hops/jumps and stomps. [ASSUMPTION] small counts, no running yet
    constexpr bool detUseStillLegRule = true;        // false = the gyro window decides HARD_IMPACT/TRAP, as before 12/02
    constexpr float detStillLegMaxDps = 260.0f;      // mean |gyro| just before contact under this = leg nearly still (300 cost a soft pass)
    constexpr uint32_t detStillLegContactMs = 14;    // ... averaged over this long before the peak (3 samples)
    constexpr float detHardRingMinG = 1.2f;          // RMS dynamic accel after contact above this = HARD_IMPACT (still leg, 5 g or more)
    constexpr uint32_t detRingFromMs = 23;           // vibration window: from this long after the peak ...
    constexpr uint32_t detRingToMs = 205;            // ... to this long after it
    constexpr float detFreeFallG = 0.4f;             // |accel| under this = airborne
    constexpr uint32_t detJumpFreeFallMinMs = 30;    // this long in free fall shortly before a 5 g+ hit = jump landing = HARD_IMPACT
    constexpr uint32_t detJumpLookbackMs = 500;      // how far back to look for the free fall
    constexpr bool detKeepTrapsStillLeg = true;      // keep-traps also protects soft peaks with a still leg at contact (12/02: two
                                                     // traps 1.1 s after a kick were merged because the leg moved to meet the ball)
    constexpr uint32_t detStillLegKeepMinGapMs = 1000;  // ... but only this far from the stronger hit: at 0.6 to 0.8 s after a
                                                        // kick it is the kicking foot landing (5 false traps in the 11/29 kick drills)
    // Running-step filter (12/11): jogging footstrikes are 4 to 14 g hits every 0.7 to 0.8 s, over the soft floor, and the
    // 12/11 GPS jog made 12 false events (8 KICK). A hit is a footstep, not reported, when it is part of that rhythm (at
    // least one other hit 0.45 to 1.1 s before or after it, and a second within 2.2 s, so the first and last strides of a
    // run count too) and does not look like a strike: the push runs mostly along the shin (y), or the leg is nearly still
    // at contact. 12/11 jog: 23/29 strides removed; 174 labeled touches (11/29, 12/02): 1 kick rhythmic, 0 removed.
    // [ASSUMPTION] one 20 s jog sample; no run-up kicks or repeated hops yet
    constexpr bool detUseStrideFilter = true;        // false = every hit is classified, as before 12/11
    constexpr float detStrideMinG = 3.5f;            // a hit this hard counts as a stride (same as the soft floor)
    constexpr uint32_t detStrideMergeMs = 300;       // peaks closer than this are one hit (ringing after a footstrike)
    constexpr uint32_t detStrideGapMinMs = 450;      // neighbouring stride: at least this far ...
    constexpr uint32_t detStrideGapMaxMs = 1100;     // ... and at most this far from the hit
    constexpr uint32_t detStrideReachMs = 2200;      // second neighbour: up to this far (two strides away)
    constexpr uint8_t detStrideMinNeighbours = 2;    // hits within detStrideReachMs (one of them within detStrideGapMaxMs)
    // Activity metrics (12/02)
    constexpr float loadDeadBandG = 0.02f;           // player load: sample-to-sample accel changes under this are noise
    constexpr float detFlightG = 0.6f;               // jump flight time = longest run under this before a jump landing (the
                                                     // shin moves in the air, so 0.4 g cuts flights short; 0.6 recovers most)
    // Impact direction (11/29): a laces kick hits the shin head-on (accel along the board's z axis), an inside-foot pass
    // hits it from the side (x). Angle = atan2(|side|, |forward|) of the impact accel with gravity removed. 11/29 live test,
    // one player, in-sample: kicks 1.6 to 25.2 deg, passes over 8.5 g 29.1 to 55.2 deg; rule went from 23/36 to 36/36 correct.
    // Depends on how the board sits in the shin guard: if it turns around the shin, x and z mix. [ASSUMPTION]
    constexpr bool detUseImpactAngle = true;         // false = kick vs pass by peak g and gyro only, as before 11/29
    constexpr float detKickMaxAngleDeg = 27.0f;      // swing + peak + angle under this = KICK, at or over = PASS (midpoint of 25.2 and 29.1)
    constexpr uint8_t detAngleForwardAxis = 2;       // board axis pointing out of the front of the shin (z)
    constexpr uint8_t detAngleSideAxis = 0;          // board axis across the shin (x). Sign ignored, so either leg works
    constexpr uint32_t detAngleGravityFromMs = 270;  // gravity estimate = mean accel from this long before the impact ...
    constexpr uint32_t detAngleGravityToMs = 95;     // ... to this long before it (before the foot meets the ball)
    constexpr uint32_t detAngleImpactHalfMs = 10;    // impact vector = mean accel within this of the peak sample (about +-2 samples)
    // Kick score (11/30): replaces the angle rule when on. A weighted sum of six measurements; KICK when it is above 0.
    // Logistic regression on 147 labeled kicks and passes from the 11/29 raw logs (sessions 3 to 8, one player).
    // Tested leave-one-session-out: 139/147 (95%) vs 122/147 (83%) for peak g + angle, and it held up when the
    // kicking style changed (session 7: 19/20 vs 11/20). [ASSUMPTION] one player; refit when more labeled data exists.
    //   peak   = peak dynamic accel (g)
    //   fwd    = |impact accel along the forward axis| (g), side = |along the side axis| (g); gravity removed as for the angle
    //   gx/gy/gz = largest |gyro| on each board axis from 150 to 10 ms before contact (dps). gy = twist around the shin:
    //   an inside-foot pass turns the leg outward, a kick swings straight
    constexpr bool detUseKickScore = true;           // false = peak g + gyro + impact angle (detUseImpactAngle), as before 11/30
    constexpr float detScoreWPeak = 0.426764f;
    constexpr float detScoreWFwd = 0.447022f;
    constexpr float detScoreWSide = -0.502559f;
    constexpr float detScoreWGx = 0.007743f;
    constexpr float detScoreWGy = -0.009896f;
    constexpr float detScoreWGz = -0.007135f;
    constexpr float detScoreBias = -3.566428f;
    // KICK when the score is above this. 0 = the logistic fit's own boundary (11/29 player). 1.0 since 11/30: a second
    // player's 6 known passes scored up to 0.88 and their 5 known kicks 2.1+, and 1.0 costs the 11/29 player 2 of 147
    // touches (held out per session). Players differ: tune per player once a warm-up exists. [ASSUMPTION] 11 touches
    constexpr float detScoreCutoff = 1.0f;
    constexpr uint32_t detScoreSwingFromMs = 150;    // swing window for gx/gy/gz: from this long before contact ...
    constexpr uint32_t detScoreSwingToMs = 10;       // ... to this long before it (contact itself excluded)
    constexpr uint32_t detGyroBeforeMs = 150;        // gyro window around the impact: the swing comes before ball contact
    constexpr uint32_t detGyroAfterMs = 50;          // must stay <= detRefractoryMs (the detector clamps it)
    constexpr uint32_t detBaselineWindowMs = 5000;   // trailing window for the threshold statistics
    constexpr uint32_t detBaselineHopMs = 1000;      // threshold refreshed this often
}
