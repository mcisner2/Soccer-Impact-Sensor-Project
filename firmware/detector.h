// detector.h
// Peak detector (spec 5.2). Streaming C++ port of detect_events() in peak_detection_prototype.py.
// Feed it one calibrated sample at a time (gyro bias already removed, see calibration::apply()).
// Fixed memory, no heap, no Arduino calls, so it also builds on a laptop for host tests.
//
// Classes (decision table, a = peak dynamic acceleration, g = largest gyro magnitude from 150 ms before to 50 ms after):
//                         g >= kick min gyro       pass gyro <= g < kick min gyro   g < pass gyro
//   a >= kick min peak    KICK                     PASS                             HARD_IMPACT
//   5 g <= a < kick min   PASS                     PASS                             HARD_IMPACT
//   soft floor <= a < 5   PASS                     PASS                             TRAP
// Peak acceleration decides kick vs pass, the gyro only says whether there was a swing at all.
// With useImpactAngle on, a KICK also needs the impact to hit the shin head-on: the angle between the impact acceleration
// (gravity removed) and the forward axis must be under kickMaxAngleDeg, otherwise it is a PASS (inside-foot contact).
// With useKickScore on, KICK vs PASS for a strong swinging hit is decided by a weighted score instead (config.h,
// "Kick score"): peak g, the forward and side parts of the impact, and the largest swing on each gyro axis.
// With useStillLegRule on, a hit with the leg nearly still at contact is a HARD_IMPACT when it follows free fall (a jump)
// or rings afterwards (a stomp or landing, 5 g or more), otherwise a TRAP; only moving-leg hits reach the kick score.
// With keepTraps on, the refractory period does not remove a peak that would be a TRAP (under minPeakG, gyro under
// passGyroDps) when the stronger peak is at least trapKeepMinGapMs away: a trap right after a kick stays its own event.
// With classifyPassTrap off it is the original rule: g >= kickGyroDps = KICK, otherwise HARD_IMPACT, floor 5 g.
//
// How it differs from the Python on purpose:
//  - The threshold is causal: each 1 s block uses the 5 s that ended before the block started. (The prototype's
//    batch version also looked at the block itself. On the synthetic sessions both gave identical events.)
//  - An event comes out about one refractory period (config::detRefractoryMs) after the impact, not 50 ms as spec 5.2 says,
//    because "highest peak within the refractory period wins" cannot be decided any sooner.

#pragma once
#include <math.h>
#include <stdint.h>
#include <stddef.h>
#include "sampler.h"
#include "config.h"

enum class EventClass : uint8_t
{
    unknown = 0,
    kick = 1,        // spec 6.3 codes
    hardImpact = 2,
    pass = 3,        // a swing with a peak under the kick limit, or a big peak with a swing too slow for a kick
    trap = 4         // soft contact with almost no swing: the leg absorbing a ball
};

struct DetectedEvent
{
    EventClass eventClass = EventClass::unknown;
    uint32_t tMs = 0;          // timestamp of the impact sample
    float peakAccelG = 0.0f;   // peak dynamic acceleration, | |a| - 1 g |
    float peakGyroDps = 0.0f;  // largest |gyro| in the window around the impact
    float confidence = 0.0f;   // 0 to 1. Multiply by 100 for the spec's u8
    float thresholdG = 0.0f;   // threshold that was in force at the impact
    float impactAngleDeg = -1.0f;  // impact direction, 0 = straight along the forward axis, 90 = from the side. -1 = not enough history
    float swingAtContactDps = NAN;  // mean |gyro| just before contact (still-leg rule); NAN = not computed
    float ringG = NAN;              // RMS dynamic accel after contact (vibration); NAN = not computed
    float freeFallMs = 0.0f;        // longest stretch under detFreeFallG shortly before contact
    float flightMs = 0.0f;          // jump landings only: time in the air (under flightG), for jump height = g t^2 / 8
    float swingDps = NAN;          // swing speed: largest |gyro| from scoreSwingFrom to scoreSwingTo ms before contact (the
                                   // leg's speed before the ball is hit, contact excluded). NAN = not enough history
    float kickScore = NAN;         // above scoreCutoff = KICK (useKickScore). NAN = not computed (soft hit, no swing, or not enough history)
};

struct DetectorParams
{
    uint32_t sampleRateHz;
    float kMad;
    float minPeakG;
    float kickGyroDps;       // old rule only (classifyPassTrap off)
    bool classifyPassTrap;   // false = only KICK / HARD_IMPACT, same as the Python prototype
    float softMinPeakG;      // threshold floor used instead of minPeakG when classifyPassTrap is on (never above minPeakG)
    float passGyroDps;
    float kickMinPeakG;      // classifyPassTrap on: a swing with a peak at or above this is a KICK
    float kickMinGyroDps;    // classifyPassTrap on: and the swing must be at least this fast
    bool useImpactAngle;     // classifyPassTrap on: and the impact angle must be under kickMaxAngleDeg
    bool useKickScore;       // classifyPassTrap on: KICK vs PASS by the weighted score below (replaces the peak/angle rule)
    float scoreWPeak, scoreWFwd, scoreWSide, scoreWGx, scoreWGy, scoreWGz, scoreBias;
    float scoreCutoff;       // KICK when the score is above this
    uint32_t scoreSwingFromMs, scoreSwingToMs;
    bool useStillLegRule;    // classifyPassTrap on: leg still at contact -> HARD_IMPACT (rings, or jump) or TRAP (cushioned)
    float stillLegMaxDps, hardRingMinG, freeFallG, flightG;
    uint32_t stillLegContactMs, ringFromMs, ringToMs, jumpFreeFallMinMs, jumpLookbackMs;
    bool keepTrapsStillLeg;  // keep-traps also protects soft peaks with a still leg at contact ...
    uint32_t stillLegKeepMinGapMs;  // ... at least this far from the stronger peak
    bool useStrideFilter;    // a rhythmic hit along the shin or with a still leg is a running footstep: not reported
    float strideMinG;
    uint32_t strideMergeMs, strideGapMinMs, strideGapMaxMs, strideReachMs;
    uint8_t strideMinNeighbours;
    bool keepTraps;          // classifyPassTrap on: a trap-like peak survives a stronger neighbour at least trapKeepMinGapMs away
    uint32_t trapKeepMinGapMs;
    float kickMaxAngleDeg;
    uint8_t angleForwardAxis, angleSideAxis;  // 0 = x, 1 = y, 2 = z
    uint32_t angleGravityFromMs, angleGravityToMs, angleImpactHalfMs;
    uint32_t refractoryMs;
    uint32_t gyroBeforeMs;
    uint32_t gyroAfterMs;
    uint32_t baselineWindowMs;
    uint32_t baselineHopMs;

    static DetectorParams fromConfig();  // everything from config.h, sample rate = config::imuOdrHz
};

class Detector
{
    public:
        // Capacities. The constructor clamps the parameters to these.
        static constexpr size_t maxBaselineSamples = 1280;  // 5 s at up to 256 Hz
        static constexpr size_t historySamples = 1024;      // gyro/accel/time history, 4.65 s at 220 Hz. Must exceed gyroBefore + 2 x refractory, or close peaks get resolved apart
        static constexpr size_t maxClusterPeaks = 16;       // peaks closer together than the refractory period
        static constexpr size_t eventQueueSize = 16;

        explicit Detector(const DetectorParams& params = DetectorParams::fromConfig());

        void reset();                    // new session: forgets everything, including the threshold history
        void feed(const ImuSample& s);   // once per sample, in order. Events appear via popEvent()
        void flush();                    // end of session: decide what is still pending, using the data seen so far

        bool popEvent(DetectedEvent& out);
        size_t eventsWaiting() const { return queueCount; }

        uint32_t droppedEvents() const { return dropped; }          // queue was full, caller is not draining it
        uint32_t forcedResolves() const { return forced; }          // a run of peaks got too long and was decided early
        uint32_t footstepsDropped() const { return footsteps; }     // hits the running-step filter did not report
        float currentThresholdG() const { return thrCur; }

    private:
        struct Peak
        {
            uint32_t index;
            float height;
            float threshold;
        };

        void updateThreshold(uint32_t idx);
        float thresholdAt(uint32_t peakIndex) const;
        void onPeak(uint32_t peakIndex, float height);
        void noteStride(uint32_t peakIndex, float height);
        bool inStrideRhythm(uint32_t peakIndex) const;
        bool isFootstep(uint32_t peakIndex, uint32_t oldestKept, uint32_t lastIdx) const;
        void resolveCluster(uint32_t lastIdx);
        void pushEvent(const DetectedEvent& e);
        float impactAngle(uint32_t peakIndex, uint32_t oldestKept, uint32_t lastIdx) const;
        float gyroPeakAround(uint32_t peakIndex, uint32_t oldestKept, uint32_t lastIdx) const;
        float swingAtContact(uint32_t peakIndex, uint32_t oldestKept) const;
        float ringAfter(uint32_t peakIndex, uint32_t lastIdx) const;
        float freeFallBefore(uint32_t peakIndex, uint32_t oldestKept, float thresholdG) const;
        bool impactVector(uint32_t peakIndex, uint32_t oldestKept, uint32_t lastIdx, float out[3]) const;
        float kickScore(uint32_t peakIndex, float peakG, uint32_t oldestKept, uint32_t lastIdx) const;
        float swingPeak(uint32_t peakIndex, uint32_t oldestKept) const;

        DetectorParams cfg;
        float floorG;  // lowest threshold the detector will use
        uint32_t refractorySamples, gyroBeforeSamples, gyroAfterSamples, windowSamples, hopSamples;
        uint32_t angleGravityFromSamples, angleGravityToSamples, angleImpactHalfSamples, trapKeepMinGapSamples;
        uint32_t scoreSwingFromSamples, scoreSwingToSamples;
        uint32_t stillLegContactSamples, ringFromSamples, ringToSamples, jumpLookbackSamples, stillLegKeepMinGapSamples;
        uint32_t strideMergeSamples, strideGapMinSamples, strideGapMaxSamples, strideReachSamples;

        uint32_t count = 0;  // samples fed since reset(), index of the next sample

        // causal threshold
        float baseline[maxBaselineSamples];
        float scratch[maxBaselineSamples];
        float thrCur = 0.0f, thrPrev = 0.0f;
        bool thrFromData = false, thrPrevFromData = false;  // false until a threshold has been computed from real samples (the first second)
        uint32_t curBlockStart = 0;

        // history for the gyro window and timestamps, indexed by sample number modulo historySamples
        float gyroMag[historySamples];
        uint32_t timeMs[historySamples];
        float accelHist[historySamples][3];  // raw accel vector (g), for the impact angle and the kick score. 12 KB
        float gyroHist[historySamples][3];   // calibrated gyro per axis (dps), for the kick score. 12 KB

        // local-maximum tracking (same rules as scipy's find_peaks, including flat tops)
        float prev = 0.0f;
        bool canPeak = false;
        uint32_t leftIdx = 0;

        // peaks above the threshold that are still close enough together to compete
        Peak cluster[maxClusterPeaks];
        size_t clusterCount = 0;

        // recent hard hits for the running-step filter (one per stride after merging), oldest first, ring buffer
        static constexpr size_t maxStrides = 32;  // > (history 4.65 s + reach 2.2 s) / merge gap 0.3 s
        uint32_t strideIdx[maxStrides];
        float strideHeight[maxStrides];
        size_t strideHead = 0, strideCount = 0;

        DetectedEvent queue[eventQueueSize];
        size_t queueHead = 0, queueCount = 0;
        uint32_t dropped = 0, forced = 0, footsteps = 0;
};
