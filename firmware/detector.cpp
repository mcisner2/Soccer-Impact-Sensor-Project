// detector.cpp
// Streaming port of detect_events() from peak_detection_prototype.py. See detector.h for the two deliberate differences.
//
// The Python calls scipy.signal.find_peaks(height=threshold, distance=refractory). That does three things in order:
//  1. finds local maxima (a flat top counts once, at its middle sample; the first and last sample never count)
//  2. drops maxima below the threshold at their own position
//  3. among what is left, keeps the tallest peak and removes everything closer than `distance` samples to it,
//     then repeats with the next tallest that is still standing
// Step 3 needs to see a whole run of close peaks before it can decide, so peaks are collected into a "cluster"
// (each peak less than `distance` after the previous one) and the cluster is decided once nothing new can join it.
// Peaks in different clusters are at least `distance` apart, so they never affect each other.

#include <math.h>
#include <algorithm>
#include "detector.h"

namespace
{
    // numpy.median: the middle value, or the mean of the two middle values. Reorders the array.
    float medianOf(float* values, size_t n)
    {
        if (n == 0)
        {
            return 0.0f;
        }

        size_t mid = n / 2;
        std::nth_element(values, values + mid, values + n);
        float upper = values[mid];
        if (n % 2 == 1)
        {
            return upper;
        }

        float lower = *std::max_element(values, values + mid);
        return 0.5f * (lower + upper);
    }
}

DetectorParams DetectorParams::fromConfig()
{
    DetectorParams p;
    p.sampleRateHz = config::imuOdrHz;
    p.kMad = config::detKMad;
    p.minPeakG = config::detMinPeakG;
    p.kickGyroDps = config::detKickGyroDps;
    p.classifyPassTrap = config::detClassifyPassTrap;
    p.softMinPeakG = config::detSoftMinPeakG;
    p.passGyroDps = config::detPassGyroDps;
    p.kickMinPeakG = config::detKickMinPeakG;
    p.kickMinGyroDps = config::detKickMinGyroDps;
    p.useImpactAngle = config::detUseImpactAngle;
    p.useKickScore = config::detUseKickScore;
    p.scoreWPeak = config::detScoreWPeak;
    p.scoreWFwd = config::detScoreWFwd;
    p.scoreWSide = config::detScoreWSide;
    p.scoreWGx = config::detScoreWGx;
    p.scoreWGy = config::detScoreWGy;
    p.scoreWGz = config::detScoreWGz;
    p.scoreBias = config::detScoreBias;
    p.scoreCutoff = config::detScoreCutoff;
    p.scoreSwingFromMs = config::detScoreSwingFromMs;
    p.scoreSwingToMs = config::detScoreSwingToMs;
    p.useStillLegRule = config::detUseStillLegRule;
    p.stillLegMaxDps = config::detStillLegMaxDps;
    p.stillLegContactMs = config::detStillLegContactMs;
    p.hardRingMinG = config::detHardRingMinG;
    p.ringFromMs = config::detRingFromMs;
    p.ringToMs = config::detRingToMs;
    p.freeFallG = config::detFreeFallG;
    p.flightG = config::detFlightG;
    p.jumpFreeFallMinMs = config::detJumpFreeFallMinMs;
    p.jumpLookbackMs = config::detJumpLookbackMs;
    p.keepTrapsStillLeg = config::detKeepTrapsStillLeg;
    p.stillLegKeepMinGapMs = config::detStillLegKeepMinGapMs;
    p.useStrideFilter = config::detUseStrideFilter;
    p.strideMinG = config::detStrideMinG;
    p.strideMergeMs = config::detStrideMergeMs;
    p.strideGapMinMs = config::detStrideGapMinMs;
    p.strideGapMaxMs = config::detStrideGapMaxMs;
    p.strideReachMs = config::detStrideReachMs;
    p.strideMinNeighbours = config::detStrideMinNeighbours;
    p.keepTraps = config::detKeepTraps;
    p.trapKeepMinGapMs = config::detTrapKeepMinGapMs;
    p.kickMaxAngleDeg = config::detKickMaxAngleDeg;
    p.angleForwardAxis = config::detAngleForwardAxis;
    p.angleSideAxis = config::detAngleSideAxis;
    p.angleGravityFromMs = config::detAngleGravityFromMs;
    p.angleGravityToMs = config::detAngleGravityToMs;
    p.angleImpactHalfMs = config::detAngleImpactHalfMs;
    p.refractoryMs = config::detRefractoryMs;
    p.gyroBeforeMs = config::detGyroBeforeMs;
    p.gyroAfterMs = config::detGyroAfterMs;
    p.baselineWindowMs = config::detBaselineWindowMs;
    p.baselineHopMs = config::detBaselineHopMs;
    return p;
}

Detector::Detector(const DetectorParams& params) : cfg(params)
{
    // whole samples, rounded down, same as int(seconds * FS) in the Python
    refractorySamples = cfg.refractoryMs * cfg.sampleRateHz / 1000;
    gyroBeforeSamples = cfg.gyroBeforeMs * cfg.sampleRateHz / 1000;
    gyroAfterSamples = cfg.gyroAfterMs * cfg.sampleRateHz / 1000;
    windowSamples = cfg.baselineWindowMs * cfg.sampleRateHz / 1000;
    hopSamples = cfg.baselineHopMs * cfg.sampleRateHz / 1000;
    angleGravityFromSamples = cfg.angleGravityFromMs * cfg.sampleRateHz / 1000;
    angleGravityToSamples = cfg.angleGravityToMs * cfg.sampleRateHz / 1000;
    angleImpactHalfSamples = cfg.angleImpactHalfMs * cfg.sampleRateHz / 1000;
    trapKeepMinGapSamples = cfg.trapKeepMinGapMs * cfg.sampleRateHz / 1000;
    scoreSwingFromSamples = cfg.scoreSwingFromMs * cfg.sampleRateHz / 1000;
    stillLegContactSamples = cfg.stillLegContactMs * cfg.sampleRateHz / 1000;
    ringFromSamples = cfg.ringFromMs * cfg.sampleRateHz / 1000;
    ringToSamples = cfg.ringToMs * cfg.sampleRateHz / 1000;
    jumpLookbackSamples = cfg.jumpLookbackMs * cfg.sampleRateHz / 1000;
    stillLegKeepMinGapSamples = cfg.stillLegKeepMinGapMs * cfg.sampleRateHz / 1000;
    scoreSwingToSamples = cfg.scoreSwingToMs * cfg.sampleRateHz / 1000;
    strideMergeSamples = cfg.strideMergeMs * cfg.sampleRateHz / 1000;
    strideGapMinSamples = cfg.strideGapMinMs * cfg.sampleRateHz / 1000;
    strideGapMaxSamples = cfg.strideGapMaxMs * cfg.sampleRateHz / 1000;
    strideReachSamples = cfg.strideReachMs * cfg.sampleRateHz / 1000;
    if (strideReachSamples < strideGapMaxSamples) strideReachSamples = strideGapMaxSamples;

    // the lowest threshold in use: the soft floor when passes and traps are on, otherwise the 5 g floor
    floorG = cfg.classifyPassTrap && cfg.softMinPeakG < cfg.minPeakG ? cfg.softMinPeakG : cfg.minPeakG;

    // keep everything inside the fixed buffers
    if (refractorySamples < 1) refractorySamples = 1;
    if (hopSamples < 1) hopSamples = 1;
    if (windowSamples > maxBaselineSamples) windowSamples = maxBaselineSamples;
    if (windowSamples < hopSamples) windowSamples = hopSamples;
    // a peak is decided one refractory period after it, so the gyro window after it can't be longer than that
    if (gyroAfterSamples > refractorySamples) gyroAfterSamples = refractorySamples;
    // history must hold the window before the oldest peak that can still be waiting (see resolveCluster)
    if (gyroBeforeSamples > historySamples / 4) gyroBeforeSamples = historySamples / 4;
    if (angleGravityFromSamples > historySamples / 4) angleGravityFromSamples = historySamples / 4;
    if (angleGravityToSamples > angleGravityFromSamples) angleGravityToSamples = angleGravityFromSamples;
    if (angleImpactHalfSamples > gyroAfterSamples) angleImpactHalfSamples = gyroAfterSamples;  // samples after the peak must exist when it is decided
    if (cfg.angleForwardAxis > 2) cfg.angleForwardAxis = 2;
    if (cfg.angleSideAxis > 2) cfg.angleSideAxis = 0;
    if (scoreSwingFromSamples > historySamples / 4) scoreSwingFromSamples = historySamples / 4;
    if (stillLegContactSamples < 1) stillLegContactSamples = 1;
    if (jumpLookbackSamples > historySamples / 4) jumpLookbackSamples = historySamples / 4;
    // the vibration window must be over before the peak is decided (one refractory period later)
    if (ringToSamples > refractorySamples) ringToSamples = refractorySamples;
    if (ringFromSamples >= ringToSamples) ringFromSamples = ringToSamples > 0 ? ringToSamples - 1 : 0;
    if (scoreSwingToSamples >= scoreSwingFromSamples) scoreSwingToSamples = scoreSwingFromSamples > 0 ? scoreSwingFromSamples - 1 : 0;

    reset();
}

void Detector::reset()
{
    count = 0;
    thrCur = floorG;
    thrPrev = floorG;
    thrFromData = false;
    thrPrevFromData = false;
    curBlockStart = 0;
    prev = 0.0f;
    canPeak = false;
    leftIdx = 0;
    clusterCount = 0;
    queueHead = 0;
    queueCount = 0;
    dropped = 0;
    forced = 0;
    footsteps = 0;
    strideHead = 0;
    strideCount = 0;
}

bool Detector::popEvent(DetectedEvent& out)
{
    if (queueCount == 0)
    {
        return false;
    }

    out = queue[queueHead];
    queueHead = (queueHead + 1) % eventQueueSize;
    queueCount--;
    return true;
}

void Detector::pushEvent(const DetectedEvent& e)
{
    if (queueCount == eventQueueSize)
    {
        dropped++;
        return;
    }

    queue[(queueHead + queueCount) % eventQueueSize] = e;
    queueCount++;
}

// New threshold for the block that starts at sample `idx`, from the samples before it.
// Same as adaptive_threshold(m, causal=True) in the Python.
void Detector::updateThreshold(uint32_t idx)
{
    size_t n = idx < windowSamples ? idx : windowSamples;
    for (size_t i = 0; i < n; i++)
    {
        scratch[i] = baseline[(idx - n + i) % maxBaselineSamples];
    }

    float med = medianOf(scratch, n);
    for (size_t i = 0; i < n; i++)
    {
        scratch[i] = baseline[(idx - n + i) % maxBaselineSamples] - med;
        if (scratch[i] < 0.0f) scratch[i] = -scratch[i];
    }
    float mad = 1.4826f * medianOf(scratch, n);

    thrPrev = thrCur;
    thrPrevFromData = thrFromData;
    thrCur = fmaxf(floorG, med + cfg.kMad * mad);
    if (n > 0) thrFromData = true;
    curBlockStart = idx;
}

float Detector::thresholdAt(uint32_t peakIndex) const
{
    // a peak is only recognized after the sample following it, so it can sit in the previous block
    return peakIndex >= curBlockStart ? thrCur : thrPrev;
}

void Detector::onPeak(uint32_t peakIndex, float height)
{
    noteStride(peakIndex, height);  // before the threshold check: strides use their own fixed level
    float thr = thresholdAt(peakIndex);
    if (height < thr)
    {
        return;  // find_peaks keeps height >= threshold
    }
    bool fromData = peakIndex >= curBlockStart ? thrFromData : thrPrevFromData;
    if (!fromData && height < cfg.minPeakG)
    {
        return;  // warm-up: with no baseline yet, the soft floor could fire on ordinary vibration, so only strong peaks count
    }

    if (clusterCount > 0 && peakIndex - cluster[clusterCount - 1].index >= refractorySamples)
    {
        // too far from the run so far to compete with it: decide that run first.
        // (count is the index of the sample being processed, which is already stored)
        resolveCluster(count);
    }
    else if (clusterCount == maxClusterPeaks)
    {
        forced++;
        resolveCluster(count);
    }

    cluster[clusterCount++] = { peakIndex, height, thr };
}

// Decide the current cluster and emit its surviving peaks, oldest first. lastIdx = newest sample available.
void Detector::resolveCluster(uint32_t lastIdx)
{
    if (clusterCount == 0)
    {
        return;
    }

    uint32_t oldestKept = lastIdx >= historySamples ? lastIdx - (uint32_t)historySamples + 1 : 0;

    // gyro around each peak, and which peaks would be a TRAP (soft, no swing)
    float gyroPeaks[maxClusterPeaks];
    bool trapLike[maxClusterPeaks];
    uint32_t keepGap[maxClusterPeaks];  // how far from a stronger peak a trap-like peak must be to survive it
    for (size_t i = 0; i < clusterCount; i++)
    {
        gyroPeaks[i] = gyroPeakAround(cluster[i].index, oldestKept, lastIdx);
        bool soft = cluster[i].height < cfg.minPeakG;
        bool noSwing = gyroPeaks[i] < cfg.passGyroDps;
        keepGap[i] = trapKeepMinGapSamples;
        if (cfg.keepTrapsStillLeg && !noSwing)
        {
            float at = swingAtContact(cluster[i].index, oldestKept);
            noSwing = !isnan(at) && at < cfg.stillLegMaxDps;  // the leg may move to meet the ball, but is still at contact
            keepGap[i] = stillLegKeepMinGapSamples;
        }
        trapLike[i] = cfg.classifyPassTrap && cfg.keepTraps && soft && noSwing;
    }

    // scipy's rule: go through the peaks from the tallest down, and each one still standing removes
    // every peak closer than `distance` samples. Exception (keepTraps): a non-trap peak does not remove a trap-like
    // peak that is at least trapKeepMinGapSamples away from it.
    size_t order[maxClusterPeaks];
    bool keep[maxClusterPeaks];
    for (size_t i = 0; i < clusterCount; i++)
    {
        order[i] = i;
        keep[i] = true;
    }
    for (size_t i = 1; i < clusterCount; i++)  // insertion sort by height, ascending
    {
        size_t value = order[i];
        size_t j = i;
        while (j > 0 && cluster[order[j - 1]].height > cluster[value].height)
        {
            order[j] = order[j - 1];
            j--;
        }
        order[j] = value;
    }
    bool decided[maxClusterPeaks] = {};  // already visited (taller): a kept trap must not remove the peak that spared it
    for (size_t r = clusterCount; r-- > 0;)
    {
        size_t j = order[r];
        decided[j] = true;
        if (!keep[j])
        {
            continue;
        }
        for (size_t k = 0; k < clusterCount; k++)
        {
            if (k == j || decided[k])
            {
                continue;
            }
            uint32_t gap = cluster[j].index > cluster[k].index ? cluster[j].index - cluster[k].index : cluster[k].index - cluster[j].index;
            if (gap < refractorySamples)
            {
                bool protectedTrap = trapLike[k] && !trapLike[j] && gap >= keepGap[k];
                if (!protectedTrap)
                {
                    keep[k] = false;
                }
            }
        }
    }

    for (size_t i = 0; i < clusterCount; i++)
    {
        if (!keep[i])
        {
            continue;
        }

        const Peak& peak = cluster[i];
        float gyroPeak = gyroPeaks[i];

        if (cfg.classifyPassTrap && cfg.useStrideFilter && isFootstep(peak.index, oldestKept, lastIdx))
        {
            footsteps++;  // a running footstrike, not a touch
            continue;
        }

        DetectedEvent e;
        float angle = -1.0f;
        float score = NAN;
        float peakG = peak.height;
        bool strong = peakG >= cfg.minPeakG;  // 5 g or more: a real strike or knock, not just a soft contact
        float atContact = NAN, ring = NAN, freeFall = 0.0f;
        bool stillLegDecided = false;
        EventClass cls = EventClass::unknown;
        if (cfg.classifyPassTrap && cfg.useStillLegRule)
        {
            atContact = swingAtContact(peak.index, oldestKept);
            ring = ringAfter(peak.index, lastIdx);
            freeFall = freeFallBefore(peak.index, oldestKept, cfg.freeFallG);
            // a jump landing at any height above the soft floor (12/02: a 4.2 g landing after 191 ms in the air was missed
            // at 5 g); no pass or kick in 120 had even 20 ms of free fall before it
            if (freeFall >= (float)cfg.jumpFreeFallMinMs)
            {
                cls = EventClass::hardImpact;  // landing from a jump or hop
                stillLegDecided = true;
                e.flightMs = freeFallBefore(peak.index, oldestKept, cfg.flightG);
            }
            else if (!isnan(atContact) && atContact < cfg.stillLegMaxDps && !isnan(ring))
            {
                // leg nearly still at contact: something hit it, or it met the ball without swinging
                cls = (strong && ring > cfg.hardRingMinG) ? EventClass::hardImpact : EventClass::trap;
                stillLegDecided = true;
            }
        }
        if (stillLegDecided)
        {
            // decided above
        }
        else if (!cfg.classifyPassTrap)
        {
            cls = gyroPeak >= cfg.kickGyroDps ? EventClass::kick : EventClass::hardImpact;
        }
        else if (strong)
        {
            if (gyroPeak < cfg.passGyroDps)
            {
                cls = EventClass::hardImpact;  // hard contact, no swing: a plant, stomp or knock
            }
            else
            {
                score = cfg.useKickScore ? kickScore(peak.index, peakG, oldestKept, lastIdx) : NAN;
                bool kick;
                if (!isnan(score))
                {
                    kick = score > cfg.scoreCutoff;
                }
                else
                {
                    // score off, or not enough history for it (start of session): peak/gyro rule, plus the angle check
                    kick = peakG >= cfg.kickMinPeakG && gyroPeak >= cfg.kickMinGyroDps;
                    if (kick && cfg.useImpactAngle)
                    {
                        angle = impactAngle(peak.index, oldestKept, lastIdx);
                        // no angle either: the peak/gyro rule alone
                        kick = angle < 0.0f || angle < cfg.kickMaxAngleDeg;
                    }
                }
                cls = kick ? EventClass::kick : EventClass::pass;
            }
        }
        else
        {
            cls = gyroPeak >= cfg.passGyroDps ? EventClass::pass : EventClass::trap;
        }

        e.eventClass = cls;
        e.tMs = timeMs[peak.index % historySamples];
        e.peakAccelG = peakG;
        e.peakGyroDps = gyroPeak;
        e.thresholdG = peak.threshold;
        e.impactAngleDeg = angle >= 0.0f ? angle : impactAngle(peak.index, oldestKept, lastIdx);  // reported for every event, for tuning
        e.kickScore = score;
        e.swingDps = swingPeak(peak.index, oldestKept);
        e.swingAtContactDps = atContact;
        e.ringG = ring;
        e.freeFallMs = freeFall;

        // how far above the reference level, plus how far above the gyro gate for classes that have one, clipped to 0..1.
        // KICK and HARD_IMPACT keep the 5 g reference they always had, so their confidence does not change with the soft floor.
        float ref = strong ? fmaxf(peak.threshold, cfg.minPeakG) : peak.threshold;
        float conf = 0.5f * (peakG / ref - 1.0f);
        if (cls == EventClass::kick)
        {
            // new rule: how far past the kick peak limit. old rule: how far past the kick gyro gate
            if (!isnan(score))
            {
                conf += 0.5f * tanhf(0.5f * (score - cfg.scoreCutoff));  // margin over the cutoff: 0 at the boundary, towards 0.5 far above it
            }
            else
            {
                conf += cfg.classifyPassTrap ? 0.5f * (peakG / cfg.kickMinPeakG - 1.0f) : 0.5f * (gyroPeak / cfg.kickGyroDps - 1.0f);
            }
        }
        else if (cls == EventClass::pass)
        {
            conf += 0.5f * (gyroPeak / cfg.passGyroDps - 1.0f);
        }
        e.confidence = fminf(fmaxf(conf, 0.0f), 1.0f);

        pushEvent(e);
    }

    clusterCount = 0;
}

void Detector::feed(const ImuSample& s)
{
    uint32_t idx = count;

    // the block that starts here uses the samples before this one, so update before storing this sample
    if (idx > 0 && idx % hopSamples == 0)
    {
        updateThreshold(idx);
    }

    float a2 = s.accelG[0] * s.accelG[0] + s.accelG[1] * s.accelG[1] + s.accelG[2] * s.accelG[2];
    float dynamicG = fabsf(sqrtf(a2) - 1.0f);  // orientation-independent, spec 2
    float g2 = s.gyroDps[0] * s.gyroDps[0] + s.gyroDps[1] * s.gyroDps[1] + s.gyroDps[2] * s.gyroDps[2];

    baseline[idx % maxBaselineSamples] = dynamicG;
    gyroMag[idx % historySamples] = sqrtf(g2);
    for (int axis = 0; axis < 3; axis++)
    {
        accelHist[idx % historySamples][axis] = s.accelG[axis];
        gyroHist[idx % historySamples][axis] = s.gyroDps[axis];
    }
    timeMs[idx % historySamples] = s.tMs;

    // local maxima, same rules as find_peaks: a rise starts a candidate, a flat top keeps it,
    // the first drop after it confirms it at the middle of the flat top
    if (idx > 0)
    {
        if (dynamicG > prev)
        {
            canPeak = true;
            leftIdx = idx;
        }
        else if (dynamicG < prev)
        {
            if (canPeak)
            {
                onPeak((leftIdx + (idx - 1)) / 2, prev);
            }
            canPeak = false;
        }
    }
    prev = dynamicG;
    count = idx + 1;

    // Nothing new can join the run once a refractory period has passed since its last peak, and no
    // candidate that is still rising or flat could land inside that period.
    if (clusterCount > 0)
    {
        uint32_t lastPeak = cluster[clusterCount - 1].index;
        bool candidateCouldJoin = canPeak && (leftIdx - lastPeak < refractorySamples);
        bool tooOld = idx - cluster[0].index >= historySamples - gyroBeforeSamples - refractorySamples;
        if (idx - lastPeak >= refractorySamples && !candidateCouldJoin)
        {
            resolveCluster(idx);
        }
        else if (tooOld)
        {
            // a long unbroken run of peaks (vibration, saturation): decide early so the history never runs out
            forced++;
            resolveCluster(idx);
        }
    }
}

// Remember a hard hit for the running-step filter. Peaks closer than strideMergeSamples are one hit (the taller wins).
void Detector::noteStride(uint32_t peakIndex, float height)
{
    if (!cfg.useStrideFilter || height < cfg.strideMinG)
    {
        return;
    }
    if (strideCount > 0)
    {
        size_t last = (strideHead + strideCount - 1) % maxStrides;
        if (peakIndex - strideIdx[last] < strideMergeSamples)
        {
            if (height > strideHeight[last])
            {
                strideIdx[last] = peakIndex;
                strideHeight[last] = height;
            }
            return;
        }
    }
    if (strideCount == maxStrides)
    {
        strideHead = (strideHead + 1) % maxStrides;  // forget the oldest
        strideCount--;
    }
    size_t slot = (strideHead + strideCount) % maxStrides;
    strideIdx[slot] = peakIndex;
    strideHeight[slot] = height;
    strideCount++;
}

// Running rhythm: a remembered hit strideGapMin to strideGapMax samples before or after the peak, and at least
// strideMinNeighbours hits from strideGapMin to strideReach samples away (the stride after next, or before last)
bool Detector::inStrideRhythm(uint32_t peakIndex) const
{
    uint32_t close = 0, reach = 0;
    for (size_t k = 0; k < strideCount; k++)
    {
        uint32_t s = strideIdx[(strideHead + k) % maxStrides];
        uint32_t gap = s > peakIndex ? s - peakIndex : peakIndex - s;
        if (gap < strideGapMinSamples || gap > strideReachSamples)
        {
            continue;
        }
        reach++;
        if (gap <= strideGapMaxSamples)
        {
            close++;
        }
    }
    return close >= 1 && reach >= cfg.strideMinNeighbours;
}

// Running footstrike: part of a stride rhythm, and the push runs along the shin or the leg is nearly still at contact
// (a strike pushes the shin head-on or from the side while it swings). Hits after the peak count only once they have
// arrived, so a hit decided early (forced resolve, end of session) may see fewer neighbours.
bool Detector::isFootstep(uint32_t peakIndex, uint32_t oldestKept, uint32_t lastIdx) const
{
    if (!inStrideRhythm(peakIndex))
    {
        return false;
    }
    float atContact = swingAtContact(peakIndex, oldestKept);
    if (!isnan(atContact) && atContact < cfg.stillLegMaxDps)
    {
        return true;
    }
    float d[3];
    if (!impactVector(peakIndex, oldestKept, lastIdx, d))
    {
        return false;
    }
    uint8_t along = (uint8_t)(3 - cfg.angleForwardAxis - cfg.angleSideAxis);  // the axis along the shin (y)
    if (along > 2) return false;
    float a = fabsf(d[along]);
    return a > fabsf(d[cfg.angleForwardAxis]) && a > fabsf(d[cfg.angleSideAxis]);
}

// mean |gyro| over the few samples just before the peak: how fast the leg was moving at contact. NAN without history.
float Detector::swingAtContact(uint32_t peakIndex, uint32_t oldestKept) const
{
    if (peakIndex < stillLegContactSamples || peakIndex - stillLegContactSamples < oldestKept)
    {
        return NAN;
    }
    float sum = 0.0f;
    for (uint32_t j = peakIndex - stillLegContactSamples; j < peakIndex; j++)
    {
        sum += gyroMag[j % historySamples];
    }
    return sum / stillLegContactSamples;
}

// RMS of the dynamic accel (| |a| - 1 g |) from ringFrom to ringTo samples after the peak: vibration through the shin.
// NAN when those samples have not arrived (only possible at the end of a session).
float Detector::ringAfter(uint32_t peakIndex, uint32_t lastIdx) const
{
    if (peakIndex + ringToSamples > lastIdx + 1)
    {
        return NAN;
    }
    float sum = 0.0f;
    uint32_t n = 0;
    for (uint32_t j = peakIndex + ringFromSamples; j < peakIndex + ringToSamples; j++, n++)
    {
        const float* a = accelHist[j % historySamples];
        float dyn = fabsf(sqrtf(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]) - 1.0f);
        sum += dyn * dyn;
    }
    return n ? sqrtf(sum / n) : NAN;
}

// longest run (ms) with |accel| under freeFallG in the lookback window before contact: airborne before a landing
float Detector::freeFallBefore(uint32_t peakIndex, uint32_t oldestKept, float thresholdG) const
{
    uint32_t first = peakIndex > jumpLookbackSamples ? peakIndex - jumpLookbackSamples : 0;
    if (first < oldestKept) first = oldestKept;
    uint32_t last = peakIndex > stillLegContactSamples ? peakIndex - stillLegContactSamples : 0;
    uint32_t run = 0, best = 0;
    for (uint32_t j = first; j < last; j++)
    {
        const float* a = accelHist[j % historySamples];
        bool air = a[0] * a[0] + a[1] * a[1] + a[2] * a[2] < thresholdG * thresholdG;
        run = air ? run + 1 : 0;
        if (run > best) best = run;
    }
    return best * 1000.0f / cfg.sampleRateHz;
}

// largest |gyro| from gyroBefore samples before to gyroAfter samples after the impact, clipped to what exists
float Detector::gyroPeakAround(uint32_t peakIndex, uint32_t oldestKept, uint32_t lastIdx) const
{
    uint32_t first = peakIndex > gyroBeforeSamples ? peakIndex - gyroBeforeSamples : 0;
    if (first < oldestKept) first = oldestKept;
    uint32_t last = peakIndex + gyroAfterSamples;
    if (last > lastIdx) last = lastIdx;

    float gyroPeak = 0.0f;
    for (uint32_t j = first; j <= last; j++)
    {
        gyroPeak = fmaxf(gyroPeak, gyroMag[j % historySamples]);
    }
    return gyroPeak;
}

// Impact accel vector with gravity removed: mean around the peak minus the mean shortly before it. False when the history
// does not reach back far enough (the first fraction of a second of a session) or the samples after the peak are missing.
bool Detector::impactVector(uint32_t peakIndex, uint32_t oldestKept, uint32_t lastIdx, float out[3]) const
{
    if (peakIndex < angleGravityFromSamples || peakIndex - angleGravityFromSamples < oldestKept)
    {
        return false;
    }
    if (peakIndex + angleImpactHalfSamples > lastIdx || angleGravityFromSamples <= angleGravityToSamples)
    {
        return false;
    }
    float gravity[3] = { 0.0f, 0.0f, 0.0f };
    uint32_t n = 0;
    for (uint32_t j = peakIndex - angleGravityFromSamples; j < peakIndex - angleGravityToSamples; j++, n++)
    {
        for (int axis = 0; axis < 3; axis++) gravity[axis] += accelHist[j % historySamples][axis];
    }
    float impact[3] = { 0.0f, 0.0f, 0.0f };
    uint32_t m = 0;
    for (uint32_t j = peakIndex - angleImpactHalfSamples; j <= peakIndex + angleImpactHalfSamples; j++, m++)
    {
        for (int axis = 0; axis < 3; axis++) impact[axis] += accelHist[j % historySamples][axis];
    }
    for (int axis = 0; axis < 3; axis++) out[axis] = impact[axis] / m - gravity[axis] / n;
    return true;
}

// Weighted kick score (config.h "Kick score"). NAN when the impact vector or the swing window is not available.
float Detector::kickScore(uint32_t peakIndex, float peakG, uint32_t oldestKept, uint32_t lastIdx) const
{
    float d[3];
    if (!impactVector(peakIndex, oldestKept, lastIdx, d))
    {
        return NAN;
    }
    if (peakIndex < scoreSwingFromSamples || peakIndex - scoreSwingFromSamples < oldestKept)
    {
        return NAN;
    }
    float swing[3] = { 0.0f, 0.0f, 0.0f };
    for (uint32_t j = peakIndex - scoreSwingFromSamples; j < peakIndex - scoreSwingToSamples; j++)
    {
        for (int axis = 0; axis < 3; axis++) swing[axis] = fmaxf(swing[axis], fabsf(gyroHist[j % historySamples][axis]));
    }
    float fwd = fabsf(d[cfg.angleForwardAxis]);
    float side = fabsf(d[cfg.angleSideAxis]);
    return cfg.scoreBias + cfg.scoreWPeak * peakG + cfg.scoreWFwd * fwd + cfg.scoreWSide * side
         + cfg.scoreWGx * swing[0] + cfg.scoreWGy * swing[1] + cfg.scoreWGz * swing[2];
}

// Swing speed (12/05): largest |gyro| from scoreSwingFrom to scoreSwingTo ms before contact, the same window as the kick
// score's gx/gy/gz. Leaves out contact and after, where the knock itself spins the shin (a 3325 dps peak on 12/03).
// NAN if the history does not reach back that far (start of a session).
float Detector::swingPeak(uint32_t peakIndex, uint32_t oldestKept) const
{
    if (peakIndex < scoreSwingFromSamples || peakIndex - scoreSwingFromSamples < oldestKept)
    {
        return NAN;
    }
    float best = 0.0f;
    for (uint32_t j = peakIndex - scoreSwingFromSamples; j < peakIndex - scoreSwingToSamples; j++)
    {
        best = fmaxf(best, gyroMag[j % historySamples]);
    }
    return best;
}

// Direction of the impact: mean accel around the peak minus the mean accel shortly before it (gravity plus the slow
// part of the swing), then the angle between that vector's forward and side parts. -1 if the history does not
// reach back far enough (the first fraction of a second of a session) or the impact vector has no forward/side part.
float Detector::impactAngle(uint32_t peakIndex, uint32_t oldestKept, uint32_t lastIdx) const
{
    float d[3];
    if (!impactVector(peakIndex, oldestKept, lastIdx, d))
    {
        return -1.0f;
    }
    float forward = fabsf(d[cfg.angleForwardAxis]);
    float side = fabsf(d[cfg.angleSideAxis]);
    if (forward == 0.0f && side == 0.0f)
    {
        return -1.0f;
    }
    return atan2f(side, forward) * 57.29578f;
}

void Detector::flush()
{
    if (count > 0)
    {
        resolveCluster(count - 1);
    }
}
