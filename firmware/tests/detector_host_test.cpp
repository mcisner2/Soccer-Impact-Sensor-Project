// detector_host_test.cpp
// Tests detector.cpp on a laptop, no ESP32 needed. From the firmware folder (tests live in tests/ so the Arduino build ignores their main()):
//   g++ -std=c++17 -Wall -Wextra -I. detector.cpp tests/detector_host_test.cpp -o det_test && ./det_test
// Tests 1 to 14 run in legacy mode (no PASS/TRAP), tests 15 onward check the PASS and TRAP rules with the default settings.
// Samples are built so the dynamic acceleration equals the number you ask for: accel = (0, 0, 1 + g) gives | |a| - 1 | = g.

#include <stdio.h>
#include <math.h>
#include <vector>
#include "detector.h"

namespace
{
    int failures = 0;

    #define CHECK(cond, msg) \
        do { if (cond) { printf("ok:   %s\n", msg); } else { printf("FAIL: %s (line %d)\n", msg, __LINE__); failures++; } } while (0)

    constexpr uint32_t fs = config::imuOdrHz;
    constexpr uint32_t refractory = config::detRefractoryMs * fs / 1000;  // samples

    struct Spike
    {
        uint32_t index;
        float accelG;
        float gyroDps;
        uint32_t gyroOffset;  // gyro spike sits this many samples BEFORE the impact, like a swing
    };

    // Quiet baseline plus spikes. Returns the number of samples fed.
    std::vector<DetectedEvent> run(Detector& det, uint32_t samples, const std::vector<Spike>& spikes, float baseG = 0.0f, bool flush = true)
    {
        std::vector<float> acc(samples, baseG), gyro(samples, 0.0f);
        for (const Spike& s : spikes)
        {
            acc[s.index] = s.accelG;
            gyro[s.index - s.gyroOffset] = s.gyroDps;
        }

        std::vector<DetectedEvent> out;
        for (uint32_t i = 0; i < samples; i++)
        {
            ImuSample sample = {};
            sample.tMs = i * 1000 / fs;
            sample.accelG[2] = 1.0f + acc[i];
            sample.gyroDps[1] = gyro[i];
            det.feed(sample);
            DetectedEvent e;
            while (det.popEvent(e)) out.push_back(e);
        }
        if (flush)
        {
            det.flush();
            DetectedEvent e;
            while (det.popEvent(e)) out.push_back(e);
        }
        return out;
    }
}

// Shipped settings with the 12/02 still-leg rules off. The synthetic swings in tests 1 to 25 stop a few samples before
// contact, which the still-leg rule (test 26) would read as a still leg; those tests cover the earlier rules.
DetectorParams earlierRules()
{
    DetectorParams p = DetectorParams::fromConfig();
    p.useStillLegRule = false;
    p.keepTrapsStillLeg = false;
    return p;
}

int main()
{
    const uint32_t kickAt = 6 * fs;

    // tests 1 to 14 check the original KICK / HARD_IMPACT rule, the same one the Python prototype has
    // Tests 1 to 24 cover the peak/gyro/angle rules, with synthetic swings on one gyro axis; the kick score (test 25)
    // would read that axis as shin twist, so it is switched off for them.
    DetectorParams legacy = earlierRules();
    legacy.classifyPassTrap = false;
    legacy.useKickScore = false;
    DetectorParams soft = earlierRules();  // PASS/TRAP on with the soft floor lowered, so TRAP can happen at all
    soft.useKickScore = false;
    soft.softMinPeakG = 2.5f;

    // 1. a clean kick and a clean hard impact
    {
        Detector det(legacy);
        auto ev = run(det, 10 * fs, { { kickAt, 12.0f, 1200.0f, 10 }, { 8 * fs, 7.0f, 100.0f, 10 } });
        CHECK(ev.size() == 2, "two spikes give two events");
        CHECK(ev.size() == 2 && ev[0].eventClass == EventClass::kick && ev[1].eventClass == EventClass::hardImpact,
              "big gyro swing = KICK, small = HARD_IMPACT");
        CHECK(ev.size() == 2 && ev[0].tMs == kickAt * 1000 / fs, "event time is the impact sample's time");
        CHECK(ev.size() == 2 && fabsf(ev[0].peakAccelG - 12.0f) < 1e-3f && fabsf(ev[0].peakGyroDps - 1200.0f) < 1e-2f,
              "peak accel and gyro reported");
        CHECK(ev.size() == 2 && ev[0].confidence > 0.0f && ev[0].confidence <= 1.0f && ev[1].confidence >= 0.0f, "confidence in 0..1");
    }

    // 2. gyro gate edges: 649 dps is not a kick, 650 is (>=)
    {
        Detector det(legacy);
        auto ev = run(det, 10 * fs, { { kickAt, 12.0f, 649.0f, 10 }, { 8 * fs, 12.0f, 650.0f, 10 } });
        CHECK(ev.size() == 2 && ev[0].eventClass == EventClass::hardImpact && ev[1].eventClass == EventClass::kick, "gate is gyro >= 650");
    }

    // 3. gyro window: the swing counts from 150 ms before the impact to 50 ms after, not outside
    {
        Detector det(legacy);
        uint32_t before = config::detGyroBeforeMs * fs / 1000;
        auto ev = run(det, 10 * fs, { { kickAt, 12.0f, 1200.0f, before }, { 8 * fs, 12.0f, 1200.0f, before + 1 } });
        CHECK(ev.size() == 2 && ev[0].eventClass == EventClass::kick && ev[1].eventClass == EventClass::hardImpact,
              "swing exactly at the window start counts, one sample earlier does not");
    }

    // 4. below the threshold is ignored
    {
        Detector det(legacy);
        auto ev = run(det, 10 * fs, { { kickAt, 4.9f, 1200.0f, 10 } });
        CHECK(ev.empty(), "4.9 g peak under the 5 g floor gives no event");
        Detector det2(legacy);
        auto ev2 = run(det2, 10 * fs, { { kickAt, 5.0f, 1200.0f, 10 } });
        CHECK(ev2.size() == 1, "a peak exactly at the threshold counts (height >= threshold)");
    }

    // 5. refractory period: the taller of two close peaks wins, far apart peaks both count
    {
        Detector det(legacy);
        auto ev = run(det, 10 * fs, { { kickAt, 12.0f, 1200.0f, 10 }, { kickAt + refractory - 1, 15.0f, 1200.0f, 10 } });
        CHECK(ev.size() == 1 && fabsf(ev[0].peakAccelG - 15.0f) < 1e-3f, "two peaks closer than the refractory period: only the taller");
        Detector det2(legacy);
        auto ev2 = run(det2, 10 * fs, { { kickAt, 12.0f, 1200.0f, 10 }, { kickAt + refractory, 15.0f, 1200.0f, 10 } });
        CHECK(ev2.size() == 2, "exactly one refractory period apart: both kept (like scipy)");
        Detector det3(legacy);
        auto ev3 = run(det3, 10 * fs, { { kickAt, 15.0f, 1200.0f, 10 }, { kickAt + refractory - 1, 12.0f, 1200.0f, 10 } });
        CHECK(ev3.size() == 1 && fabsf(ev3[0].peakAccelG - 15.0f) < 1e-3f, "the taller wins whichever comes first");
    }

    // 6. a chain 5.5, 6.5, 7.5 each 26 samples apart (less than the 33-sample refractory period):
    //    scipy keeps the tallest, removes the middle one, and the first survives because it is 52 samples from the tallest
    {
        Detector det(legacy);
        uint32_t step = refractory * 8 / 10;
        auto ev = run(det, 10 * fs, { { kickAt, 5.5f, 100.0f, 5 }, { kickAt + step, 6.5f, 100.0f, 5 }, { kickAt + 2 * step, 7.5f, 100.0f, 5 } });
        CHECK(ev.size() == 2 && fabsf(ev[0].peakAccelG - 5.5f) < 1e-3f && fabsf(ev[1].peakAccelG - 7.5f) < 1e-3f,
              "chain: tallest kept, its neighbour removed, the far end survives");
    }

    // 7. flat top: three equal samples count once, at the middle
    {
        Detector det(legacy);
        auto ev = run(det, 10 * fs, { { kickAt, 8.0f, 100.0f, 5 }, { kickAt + 1, 8.0f, 100.0f, 5 }, { kickAt + 2, 8.0f, 100.0f, 5 } });
        CHECK(ev.size() == 1 && ev[0].tMs == (kickAt + 1) * 1000 / fs, "flat top = one event at its middle sample");
    }

    // 8. first and last sample can never be a peak
    {
        Detector det(legacy);
        auto ev = run(det, 10 * fs, { { 0, 9.0f, 0.0f, 0 }, { 10 * fs - 1, 9.0f, 0.0f, 0 } });
        CHECK(ev.empty(), "a high first or last sample is not a peak");
        Detector det2(legacy);
        auto ev2 = run(det2, 10 * fs, { { 1, 9.0f, 0.0f, 1 }, { 10 * fs - 2, 9.0f, 0.0f, 1 } });
        CHECK(ev2.size() == 2, "samples 1 and n-2 can be peaks (flush decides the last one)");
    }

    // 9. when does the event appear? One refractory period after the impact, never earlier, and flush() forces it sooner
    {
        Detector det(legacy);
        std::vector<float> dummy;
        uint32_t appeared = 0;
        for (uint32_t i = 0; i < 10 * fs && appeared == 0; i++)
        {
            ImuSample s = {};
            s.tMs = i * 1000 / fs;
            s.accelG[2] = 1.0f + (i == kickAt ? 12.0f : 0.0f);
            det.feed(s);
            if (det.eventsWaiting() > 0) appeared = i;
        }
        CHECK(appeared == kickAt + refractory, "event appears exactly one refractory period (config::detRefractoryMs) after the impact sample");

        Detector det2(legacy);
        for (uint32_t i = 0; i <= kickAt + 5; i++)
        {
            ImuSample s = {};
            s.accelG[2] = 1.0f + (i == kickAt ? 12.0f : 0.0f);
            det2.feed(s);
        }
        CHECK(det2.eventsWaiting() == 0, "not decided yet 5 samples after the impact");
        det2.flush();
        CHECK(det2.eventsWaiting() == 1, "flush() decides it with the data available");
    }

    // 10. the adaptive threshold: a steady 2 g vibration with some spread raises it above 5 g, and then a 6 g peak is ignored
    {
        Detector det(legacy);
        std::vector<Spike> none;
        uint32_t n = 12 * fs;
        std::vector<DetectedEvent> ev;
        // alternating 0.5 g / 3.5 g: median 2 g, every deviation 1.5 g, so MAD = 1.4826 * 1.5 and the threshold is about 2 + 8 * 2.2 = 20 g
        for (uint32_t i = 0; i < n; i++)
        {
            ImuSample s = {};
            s.tMs = i * 1000 / fs;
            float dyn = (i % 2 == 0) ? 0.5f : 3.5f;
            if (i == 8 * fs + 1) dyn = 6.0f;
            s.accelG[2] = 1.0f + dyn;
            det.feed(s);
        }
        det.flush();
        DetectedEvent e;
        int events = 0;
        while (det.popEvent(e)) events++;
        CHECK(det.currentThresholdG() > 10.0f, "threshold rises above the 5 g floor in a vibrating baseline");
        CHECK(events == 0, "so a 6 g peak in that baseline is not an event");
    }

    // 11. the threshold is causal: a loud first second cannot raise its own threshold, only the blocks after it
    {
        Detector det(legacy);
        for (uint32_t i = 0; i < fs; i++)  // exactly the first 1 s block (samples 0 to fs-1), loud chatter
        {
            ImuSample s = {};
            s.accelG[2] = 1.0f + ((i % 2 == 0) ? 0.5f : 3.5f);
            det.feed(s);
        }
        CHECK(det.currentThresholdG() == config::detMinPeakG, "first block: no history yet, threshold stays at the floor");
        ImuSample s = {};
        s.accelG[2] = 1.0f;
        det.feed(s);  // first sample of block 2: now the loud block counts
        CHECK(det.currentThresholdG() > 10.0f, "second block: threshold built from the loud first block");
    }

    // 12. reset() starts clean
    {
        Detector det(legacy);
        run(det, 4 * fs, { { 2 * fs, 12.0f, 1200.0f, 10 } }, 2.0f, false);
        det.reset();
        CHECK(det.currentThresholdG() == config::detMinPeakG && det.eventsWaiting() == 0 && det.droppedEvents() == 0,
              "reset() clears threshold, pending events and counters");
        auto ev = run(det, 10 * fs, { { kickAt, 12.0f, 1200.0f, 10 } });
        CHECK(ev.size() == 1, "works normally after reset()");
    }

    // 13. a full queue drops and counts instead of overwriting or crashing
    {
        Detector det(legacy);
        std::vector<Spike> many;
        for (uint32_t k = 0; k < 20; k++) many.push_back({ 2 * fs + k * 2 * fs, 9.0f, 1000.0f, 5 });  // 2 s apart, wider than the refractory period
        std::vector<float> acc(46 * fs, 0.0f);
        for (const Spike& s : many) acc[s.index] = s.accelG;
        for (uint32_t i = 0; i < acc.size(); i++)
        {
            ImuSample s = {};
            s.accelG[2] = 1.0f + acc[i];
            det.feed(s);  // never popped
        }
        det.flush();
        CHECK(det.eventsWaiting() == Detector::eventQueueSize && det.droppedEvents() == 20 - Detector::eventQueueSize,
              "20 events with nobody reading: 16 kept, 4 counted as dropped");
    }

    // 14. a long run of peaks every 10 samples (vibration) never crashes and is decided early rather than growing forever
    {
        Detector det(legacy);
        uint32_t n = 20 * fs;
        uint32_t events = 0;
        for (uint32_t i = 0; i < n; i++)
        {
            ImuSample s = {};
            s.tMs = i * 1000 / fs;
            s.accelG[2] = 1.0f + ((i % 10 == 0) ? 8.0f + (float)(i % 7) * 0.1f : 0.0f);
            det.feed(s);
            DetectedEvent e;
            while (det.popEvent(e)) events++;
        }
        CHECK(events > 0 && det.forcedResolves() > 0, "dense peaks: events still come out, run is decided early");
    }


    // 15. the decision table. Peak g decides KICK vs PASS (8.5 g), the gyro only says whether there was a swing (250 dps) and a real one (400 dps)
    {
        struct Cell { float a; float g; EventClass expect; const char* name; };
        const Cell cells[] = {
            { 12.0f, 1200.0f, EventClass::kick,       "strong contact + hard swing = KICK" },
            { 12.0f,  300.0f, EventClass::pass,       "hard contact + gentle swing = PASS" },
            { 12.0f,  500.0f, EventClass::kick,       "hard contact + medium swing = KICK (the old gyro-only rule called this PASS or HARD_IMPACT)" },
            {  7.0f, 1200.0f, EventClass::pass,       "fast swing but only a 7 g contact = PASS (the old rule called this KICK)" },
            { 12.0f,  100.0f, EventClass::hardImpact, "strong contact + no swing = HARD_IMPACT" },
            {  6.0f,  100.0f, EventClass::hardImpact, "6 g with no swing = HARD_IMPACT" },
            {  3.5f, 1200.0f, EventClass::pass,       "soft contact + hard swing = PASS" },
            {  3.5f,  400.0f, EventClass::pass,       "soft contact + medium swing = PASS" },
            {  3.5f,  100.0f, EventClass::trap,       "soft contact + no swing = TRAP" },
        };
        for (const Cell& cell : cells)
        {
            Detector det(soft);
            auto ev = run(det, 10 * fs, { { kickAt, cell.a, cell.g, 10 } });
            CHECK(ev.size() == 1 && ev[0].eventClass == cell.expect, cell.name);
        }
    }

    // 16. the edges of that table
    {
        auto classify = [&](float a, float g, bool& found) {
            Detector det(soft);
            auto ev = run(det, 10 * fs, { { kickAt, a, g, 10 } });
            found = ev.size() == 1;
            return found ? ev[0].eventClass : EventClass::unknown;
        };
        bool f = false;
        CHECK(classify(8.49f, 1200.0f, f) == EventClass::pass && classify(8.5f, 1200.0f, f) == EventClass::kick, "kick peak limit is >= 8.5 g");
        CHECK(classify(12.0f, 399.0f, f) == EventClass::pass && classify(12.0f, 400.0f, f) == EventClass::kick, "kick swing limit is >= 400 dps");
        CHECK(classify(12.0f, 249.0f, f) == EventClass::hardImpact && classify(12.0f, 250.0f, f) == EventClass::pass, "pass gyro limit is >= 250");
        CHECK(classify(4.99f, 100.0f, f) == EventClass::trap && classify(5.0f, 100.0f, f) == EventClass::hardImpact, "5 g is where a trap becomes a hard impact");
        CHECK(classify(3.5f, 249.0f, f) == EventClass::trap && classify(3.5f, 250.0f, f) == EventClass::pass, "soft contact: pass gyro limit is >= 250 there too");
        classify(2.5f, 100.0f, f);
        CHECK(f, "a 2.5 g contact exactly at the soft floor is detected");
        classify(2.49f, 100.0f, f);
        CHECK(!f, "2.49 g is below the soft floor: no event");
    }

    // 16b. shipped settings: soft floor 3.5 g. 3.4 g is invisible, 3.5 g is a TRAP (no swing) or a PASS (swing)
    {
        Detector det(earlierRules());
        auto ev = run(det, 12 * fs, { { kickAt, 3.4f, 100.0f, 10 }, { 6 * fs + 100, 3.6f, 100.0f, 10 }, { 8 * fs, 3.6f, 600.0f, 10 } });
        CHECK(ev.size() == 2 && ev[0].eventClass == EventClass::trap && ev[1].eventClass == EventClass::pass,
              "default settings: 3.4 g ignored, a soft contact without a swing is a TRAP, with a swing a PASS");
    }

    // 17. legacy mode really is the old behaviour
    {
        Detector det(legacy);
        auto ev = run(det, 10 * fs, { { kickAt, 3.5f, 100.0f, 10 }, { 8 * fs, 12.0f, 400.0f, 10 } });
        CHECK(ev.size() == 1 && ev[0].eventClass == EventClass::hardImpact, "legacy: a 3.5 g contact is ignored, a medium swing is just HARD_IMPACT");
    }

    // 18. HARD_IMPACT confidence does not change with the mode. KICK confidence is now measured against the 8.5 g limit
    {
        Detector newMode(earlierRules());
        Detector oldMode(legacy);
        auto a = run(newMode, 10 * fs, { { kickAt, 9.0f, 100.0f, 10 } });
        auto b = run(oldMode, 10 * fs, { { kickAt, 9.0f, 100.0f, 10 } });
        CHECK(a.size() == 1 && b.size() == 1 && fabsf(a[0].confidence - b[0].confidence) < 1e-6f, "HARD_IMPACT confidence is the same in both modes");
        Detector k1(soft);
        auto ek = run(k1, 10 * fs, { { kickAt, 8.6f, 1000.0f, 10 }, { 8 * fs, 17.0f, 1000.0f, 10 } });
        CHECK(ek.size() == 2 && ek[0].confidence < 0.45f && ek[1].confidence == 1.0f, "KICK confidence: low just above 8.5 g, 1.0 for a 17 g kick");
    }

    // 19. confidence for the new classes: 0 at the soft floor, rising above it, never outside 0..1
    {
        Detector det(soft);
        auto ev = run(det, 10 * fs, { { kickAt, 2.5f, 100.0f, 10 }, { 8 * fs, 4.5f, 100.0f, 10 } });
        CHECK(ev.size() == 2 && ev[0].confidence == 0.0f && ev[1].confidence > ev[0].confidence && ev[1].confidence <= 1.0f, "trap confidence is 0 at the floor and grows with the peak");
        Detector det2(soft);
        auto ev2 = run(det2, 10 * fs, { { kickAt, 12.0f, 250.0f, 10 }, { 8 * fs, 12.0f, 600.0f, 10 } });
        CHECK(ev2.size() == 2 && ev2[1].confidence > ev2[0].confidence && ev2[1].confidence <= 1.0f, "pass confidence grows with the swing");
    }

    // 20. a loud baseline still blocks soft contacts: the adaptive threshold is above the soft floor
    {
        Detector det(soft);
        uint32_t n = 12 * fs;
        for (uint32_t i = 0; i < n; i++)
        {
            ImuSample s = {};
            s.tMs = i * 1000 / fs;
            float dyn = (i % 2 == 0) ? 0.5f : 3.5f;
            if (i == 8 * fs + 1) dyn = 6.0f;
            s.accelG[2] = 1.0f + dyn;
            det.feed(s);
        }
        det.flush();
        CHECK(det.currentThresholdG() > 10.0f && det.eventsWaiting() == 0, "vibrating baseline: threshold well above the soft floor, no TRAP from a 6 g blip");
    }

    // 22. the double counts seen in the 11/22 field runs: ringing 0.42 to 0.58 s after a real hit must merge.
    //     Since 11/29 the refractory period is 1.25 s, so the 1.08 s pair from the logs (R1K 30.8 s, flagged wrong) merges too,
    //     and a second hit just past the refractory period stays its own event.
    {
        for (uint32_t gapMs : { 420u, 430u, 560u, 580u })
        {
            Detector det(soft);
            uint32_t gap = gapMs * fs / 1000;
            auto ev = run(det, 12 * fs, { { kickAt, 6.0f, 780.0f, 10 }, { kickAt + gap, 10.8f, 650.0f, 10 } });
            CHECK(ev.size() == 1 && fabsf(ev[0].peakAccelG - 10.8f) < 1e-3f, "field double count: two peaks under 0.6 s apart are one event (the taller)");
        }
        Detector det2(soft);
        uint32_t gap2 = refractory + 20;
        auto ev2 = run(det2, 12 * fs, { { kickAt, 13.9f, 690.0f, 10 }, { kickAt + gap2, 7.0f, 380.0f, 10 } });
        CHECK(ev2.size() == 2, "two hits just past the refractory period stay two events");
        Detector det3(soft);
        uint32_t gap3 = 1080 * fs / 1000;
        auto ev3 = run(det3, 12 * fs, { { kickAt, 13.9f, 690.0f, 10 }, { kickAt + gap3, 7.0f, 380.0f, 10 } });
        CHECK(ev3.size() == 1 && fabsf(ev3[0].peakAccelG - 13.9f) < 1e-3f, "the 1.08 s field pair merges into the taller hit");
    }

    // 21. a soft peak right before a kick is the same event (the tallest wins), a soft peak past the refractory period is its own event,
    //     and a plant step 1.1 s before a pass (seen in the 11/29 live test) is absorbed
    {
        Detector det(soft);
        auto ev = run(det, 10 * fs, { { kickAt - 20, 3.0f, 100.0f, 5 }, { kickAt, 12.0f, 1200.0f, 10 } });
        CHECK(ev.size() == 1 && ev[0].eventClass == EventClass::kick, "a 3 g bump 90 ms before a kick is absorbed by it");
        Detector det2(soft);
        uint32_t gap = refractory + 40;
        auto ev2 = run(det2, 10 * fs, { { kickAt - gap, 3.0f, 100.0f, 5 }, { kickAt, 12.0f, 1200.0f, 10 } });
        CHECK(ev2.size() == 2 && ev2[0].eventClass == EventClass::trap && ev2[1].eventClass == EventClass::kick, "past the refractory period: a TRAP, then a KICK, in time order");
        Detector det3(soft);
        uint32_t gap3 = 1050 * fs / 1000;
        auto ev3 = run(det3, 10 * fs, { { kickAt - gap3, 3.54f, 289.0f, 5 }, { kickAt, 5.62f, 563.0f, 10 } });
        CHECK(ev3.size() == 1 && ev3[0].eventClass == EventClass::pass && fabsf(ev3[0].peakAccelG - 5.62f) < 1e-3f, "plant 1.05 s before a pass: one PASS event");
    }

    // 23. impact direction (config::detUseImpactAngle): a head-on hit along z with a big peak is a KICK, a hit with a large
    //     side (x) part is a PASS (inside of the foot), whatever the peak. Gravity sits on y, as with the shin upright.
    {
        // feeds a quiet session with one impact of `peak` g at `angleDeg` from z (towards x) at sample `at`, swing on gyro y
        auto angled = [&](const DetectorParams& params, float peak, float angleDeg, uint32_t at, float gyroDps) {
            Detector det(params);
            float rad = angleDeg * 3.14159265f / 180.0f;
            std::vector<DetectedEvent> out;
            for (uint32_t i = 0; i < 10 * fs; i++)
            {
                ImuSample sample = {};
                sample.tMs = i * 1000 / fs;
                sample.accelG[1] = 1.0f;
                int d = (int)i - (int)at;
                if (d >= -2 && d <= 2)
                {
                    // a 5-sample bump, tallest in the middle, all along the same direction
                    float k = d == 0 ? 1.0f : (d == -1 || d == 1 ? 0.8f : 0.5f);
                    sample.accelG[0] = -peak * k * sinf(rad);
                    sample.accelG[2] = -peak * k * cosf(rad);
                }
                if (i + 10 == at) sample.gyroDps[1] = gyroDps;
                det.feed(sample);
                DetectedEvent e;
                while (det.popEvent(e)) out.push_back(e);
            }
            det.flush();
            DetectedEvent e;
            while (det.popEvent(e)) out.push_back(e);
            return out;
        };
        DetectorParams on = earlierRules();
        on.useKickScore = false;
        on.useImpactAngle = true;
        on.kickMaxAngleDeg = 27.0f;
        DetectorParams off = on;
        off.useImpactAngle = false;

        auto k15 = angled(on, 12.0f, 15.0f, kickAt, 800.0f);
        CHECK(k15.size() == 1 && k15[0].eventClass == EventClass::kick, "12 g head-on (15 deg) = KICK");
        CHECK(k15.size() == 1 && fabsf(k15[0].impactAngleDeg - 15.0f) < 1.5f, "impact angle is measured (15 deg)");
        auto p40 = angled(on, 12.0f, 40.0f, kickAt, 800.0f);
        CHECK(p40.size() == 1 && p40[0].eventClass == EventClass::pass, "12 g from the side (40 deg) = PASS");
        CHECK(p40.size() == 1 && fabsf(p40[0].impactAngleDeg - 40.0f) < 1.5f, "impact angle is measured (40 deg)");
        auto edgeIn = angled(on, 12.0f, 26.0f, kickAt, 800.0f);
        auto edgeOut = angled(on, 12.0f, 28.0f, kickAt, 800.0f);
        CHECK(edgeIn.size() == 1 && edgeIn[0].eventClass == EventClass::kick && edgeOut.size() == 1 && edgeOut[0].eventClass == EventClass::pass,
              "angle limit sits at 27 deg");
        auto offRun = angled(off, 12.0f, 40.0f, kickAt, 800.0f);
        CHECK(offRun.size() == 1 && offRun[0].eventClass == EventClass::kick, "switch off: 12 g from the side is a KICK again (peak rule only)");
        auto weak = angled(on, 7.0f, 5.0f, kickAt, 800.0f);
        CHECK(weak.size() == 1 && weak[0].eventClass == EventClass::pass, "head-on but only 7 g = PASS (peak limit still applies)");
        auto early = angled(on, 12.0f, 40.0f, 30, 800.0f);
        CHECK(early.size() == 1 && early[0].eventClass == EventClass::kick && early[0].impactAngleDeg < 0.0f,
              "first 0.27 s of a session: no angle yet, falls back to the peak rule");
    }

    // 24. keep traps (config::detKeepTraps): a trap 0.8 s after a kick (11/29: the ball coming back) stays its own event,
    //     a plant with a swing still merges, a bump closer than detTrapKeepMinGapMs still merges, and switching it off merges
    {
        DetectorParams keepOn = earlierRules();
        keepOn.useKickScore = false;
        keepOn.keepTraps = true;
        keepOn.trapKeepMinGapMs = 600;
        DetectorParams keepOff = keepOn;
        keepOff.keepTraps = false;
        uint32_t gap800 = 800 * fs / 1000, gap500 = 500 * fs / 1000;

        Detector d1(keepOn);
        auto ev1 = run(d1, 12 * fs, { { kickAt, 12.0f, 900.0f, 10 }, { kickAt + gap800, 4.0f, 180.0f, 5 } });
        CHECK(ev1.size() == 2 && ev1[0].eventClass == EventClass::kick && ev1[1].eventClass == EventClass::trap,
              "trap 0.8 s after a kick: KICK, then TRAP");
        Detector d2(keepOn);
        auto ev2 = run(d2, 12 * fs, { { kickAt, 12.0f, 900.0f, 10 }, { kickAt + gap800, 5.85f, 291.0f, 5 } });
        CHECK(ev2.size() == 1 && ev2[0].eventClass == EventClass::kick, "plant with a swing 0.8 s after a kick still merges");
        Detector d3(keepOn);
        auto ev3 = run(d3, 12 * fs, { { kickAt, 12.0f, 900.0f, 10 }, { kickAt + gap500, 4.0f, 180.0f, 5 } });
        CHECK(ev3.size() == 1 && ev3[0].eventClass == EventClass::kick, "trap-like bump 0.5 s after a kick (under 600 ms) still merges");
        Detector d4(keepOff);
        auto ev4 = run(d4, 12 * fs, { { kickAt, 12.0f, 900.0f, 10 }, { kickAt + gap800, 4.0f, 180.0f, 5 } });
        CHECK(ev4.size() == 1 && ev4[0].eventClass == EventClass::kick, "switch off: the trap merges into the kick");
        Detector d5(keepOn);
        auto ev5 = run(d5, 12 * fs, { { kickAt, 4.2f, 150.0f, 5 }, { kickAt + gap800, 4.0f, 180.0f, 5 } });
        CHECK(ev5.size() == 1 && ev5[0].eventClass == EventClass::trap && fabsf(ev5[0].peakAccelG - 4.2f) < 1e-3f,
              "two trap-like bumps 0.8 s apart: one TRAP (the taller), traps still merge with each other");
    }

    // 25. kick score (config::detUseKickScore): a head-on hit with a straight forward swing (gyro x) is a KICK; a hit
    //     with a sideways part and the shin twisting (gyro y), like an inside-foot pass, is a PASS even at 12 g
    {
        // one impact of `peak` g at `angleDeg` from z towards x, gravity on y, swing held on each gyro axis for 100 ms before contact
        auto touch = [&](const DetectorParams& params, float peak, float angleDeg, uint32_t at, float gx, float gy, float gz) {
            Detector det(params);
            float rad = angleDeg * 3.14159265f / 180.0f;
            std::vector<DetectedEvent> out;
            for (uint32_t i = 0; i < 10 * fs; i++)
            {
                ImuSample sample = {};
                sample.tMs = i * 1000 / fs;
                sample.accelG[1] = 1.0f;
                int d = (int)i - (int)at;
                if (d >= -2 && d <= 2)
                {
                    float k = d == 0 ? 1.0f : (d == -1 || d == 1 ? 0.8f : 0.5f);
                    sample.accelG[0] = -peak * k * sinf(rad);
                    sample.accelG[2] = -peak * k * cosf(rad);
                }
                if (d >= -24 && d <= -4)
                {
                    sample.gyroDps[0] = gx;
                    sample.gyroDps[1] = gy;
                    sample.gyroDps[2] = gz;
                }
                det.feed(sample);
                DetectedEvent e;
                while (det.popEvent(e)) out.push_back(e);
            }
            det.flush();
            DetectedEvent e;
            while (det.popEvent(e)) out.push_back(e);
            return out;
        };
        DetectorParams sc = earlierRules();
        sc.useKickScore = true;
        DetectorParams noScore = sc;
        noScore.useKickScore = false;
        noScore.useImpactAngle = false;

        auto kick = touch(sc, 12.0f, 10.0f, kickAt, 800.0f, 100.0f, 200.0f);
        CHECK(kick.size() == 1 && kick[0].eventClass == EventClass::kick && kick[0].kickScore > 0.0f,
              "score: 12 g head-on, straight swing = KICK");
        auto pass = touch(sc, 12.0f, 50.0f, kickAt, 400.0f, 900.0f, 500.0f);
        CHECK(pass.size() == 1 && pass[0].eventClass == EventClass::pass && pass[0].kickScore < 0.0f,
              "score: 12 g from the side with the shin twisting = PASS");
        auto twist = touch(sc, 12.0f, 10.0f, kickAt, 400.0f, 1200.0f, 500.0f);
        CHECK(twist.size() == 1 && twist[0].eventClass == EventClass::pass, "score: head-on but a strong shin twist = PASS");
        auto off = touch(noScore, 12.0f, 50.0f, kickAt, 400.0f, 900.0f, 500.0f);
        CHECK(off.size() == 1 && off[0].eventClass == EventClass::kick && isnan(off[0].kickScore),
              "score off (and angle off): the same hit is a KICK by peak g alone");
        auto early = touch(sc, 12.0f, 50.0f, 30, 400.0f, 900.0f, 500.0f);
        CHECK(early.size() == 1 && isnan(early[0].kickScore), "first 0.27 s of a session: no score, falls back to the older rule");
        auto soft4 = touch(sc, 4.8f, 10.0f, kickAt, 800.0f, 100.0f, 200.0f);  // about 3.9 g once gravity is taken off
        CHECK(soft4.size() == 1 && soft4[0].eventClass == EventClass::pass && soft4[0].peakAccelG < 5.0f,
              "score: a touch under 5 g is never a KICK (soft hits stay PASS/TRAP)");
        CHECK(kick.size() == 1 && kick[0].confidence > 0.5f && pass.size() == 1, "score: a clear kick gets a high confidence");
        // the cutoff: the same hit flips from KICK to PASS when the cutoff is raised past its score
        DetectorParams high = sc;
        high.scoreCutoff = kick.size() == 1 ? kick[0].kickScore + 0.5f : 100.0f;
        auto flipped = touch(high, 12.0f, 10.0f, kickAt, 800.0f, 100.0f, 200.0f);
        CHECK(flipped.size() == 1 && flipped[0].eventClass == EventClass::pass, "score: a hit scoring under the cutoff is a PASS");
        DetectorParams zero = sc;
        zero.scoreCutoff = 0.0f;
        CHECK(config::detScoreCutoff == 1.0f && zero.scoreCutoff == 0.0f, "score: shipped cutoff is 1.0, and it can be set per run");
    }

    // 26. still-leg rule (config::detUseStillLegRule): leg nearly still at contact -> HARD_IMPACT if the shin rings
    //     afterwards (stomp) or the hit follows free fall (jump), otherwise TRAP; a leg moving through contact is untouched
    {
        // one hit of `peak` g head-on (z), gravity on y. gyro x = `atDps` from 30 samples before contact through contact,
        // `ringG` of vibration for 40 samples after it, and `freeFallMs` of free fall ending 5 samples before contact
        auto hit = [&](const DetectorParams& params, float peak, float atDps, float ringG, uint32_t freeFallMs, uint32_t at,
                       std::vector<std::pair<uint32_t, float>> extra = {}) {
            Detector det(params);
            uint32_t ff = freeFallMs * fs / 1000;
            std::vector<DetectedEvent> out;
            for (uint32_t i = 0; i < 12 * fs; i++)
            {
                ImuSample sample = {};
                sample.tMs = i * 1000 / fs;
                sample.accelG[1] = 1.0f;
                int d = (int)i - (int)at;
                if (ff > 0 && d < -5 && d >= -5 - (int)ff)
                {
                    sample.accelG[1] = 0.0f;  // airborne
                }
                if (d >= -2 && d <= 2)
                {
                    float k = d == 0 ? 1.0f : (d == -1 || d == 1 ? 0.8f : 0.5f);
                    sample.accelG[2] = -peak * k;
                }
                if (d >= 5 && d < 45)
                {
                    sample.accelG[1] = 1.0f + (d % 2 ? ringG : -ringG);  // vibration through the shin
                }
                if (d >= -30 && d <= -1)
                {
                    sample.gyroDps[0] = atDps;
                }
                for (auto& x : extra)  // a second, soft hit: {index, peak g}; leg moving until 5 samples before it
                {
                    int e2 = (int)i - (int)x.first;
                    if (e2 >= -2 && e2 <= 2) sample.accelG[2] = -x.second * (e2 == 0 ? 1.0f : (e2 == -1 || e2 == 1 ? 0.8f : 0.5f));
                    if (e2 >= -30 && e2 <= -6) sample.gyroDps[0] = 320.0f;
                }
                det.feed(sample);
                DetectedEvent e;
                while (det.popEvent(e)) out.push_back(e);
            }
            det.flush();
            DetectedEvent e;
            while (det.popEvent(e)) out.push_back(e);
            return out;
        };
        DetectorParams sl = DetectorParams::fromConfig();
        sl.useStillLegRule = true;
        sl.keepTrapsStillLeg = true;
        DetectorParams off = sl;
        off.useStillLegRule = false;
        off.keepTrapsStillLeg = false;

        auto stomp = hit(sl, 7.0f, 50.0f, 2.0f, 0, kickAt);
        CHECK(stomp.size() == 1 && stomp[0].eventClass == EventClass::hardImpact && stomp[0].ringG > 1.2f,
              "still leg: 7 g that rings afterwards = HARD_IMPACT (stomp)");
        auto inside = hit(sl, 6.5f, 50.0f, 0.3f, 0, kickAt);
        CHECK(inside.size() == 1 && inside[0].eventClass == EventClass::trap, "still leg: 6.5 g, cushioned = TRAP (inside-foot trap)");
        auto sole = hit(sl, 4.5f, 50.0f, 0.3f, 0, kickAt);
        CHECK(sole.size() == 1 && sole[0].eventClass == EventClass::trap, "still leg: soft and cushioned = TRAP (sole trap)");
        auto jump = hit(sl, 8.0f, 400.0f, 0.5f, 100, kickAt);
        CHECK(jump.size() == 1 && jump[0].eventClass == EventClass::hardImpact && jump[0].freeFallMs >= 30.0f,
              "100 ms of free fall before an 8 g hit = HARD_IMPACT (jump landing), even with the leg moving");
        CHECK(jump.size() == 1 && jump[0].flightMs >= 95.0f && jump[0].flightMs <= 130.0f,
              "jump landing reports its flight time (about 100 ms airborne)");
        CHECK(stomp.size() == 1 && stomp[0].flightMs == 0.0f, "a stomp has no flight time");
        auto hop = hit(sl, 8.0f, 400.0f, 0.5f, 20, kickAt);
        CHECK(hop.size() == 1 && hop[0].eventClass != EventClass::hardImpact, "20 ms of free fall is not a jump");
        auto kick = hit(sl, 12.0f, 800.0f, 0.5f, 0, kickAt);
        CHECK(kick.size() == 1 && kick[0].eventClass == EventClass::kick && kick[0].swingAtContactDps > 700.0f,
              "leg swinging through contact: the still-leg rule leaves it to the kick score (KICK)");
        auto oldRule = hit(off, 6.5f, 50.0f, 0.3f, 0, kickAt);
        CHECK(oldRule.size() == 1 && oldRule[0].eventClass == EventClass::hardImpact && isnan(oldRule[0].ringG),
              "switch off: a still-leg 6.5 g hit is HARD_IMPACT by the gyro window, as before");

        // keep-traps by the still leg: a soft trap 1.1 s after a kick, the leg moving to meet the ball but still at contact
        uint32_t trapAt = kickAt + 1100 * fs / 1000;
        auto kept = hit(sl, 12.0f, 800.0f, 0.5f, 0, kickAt, { { trapAt, 4.8f } });
        CHECK(kept.size() == 2 && kept[0].eventClass == EventClass::kick && kept[1].eventClass == EventClass::trap,
              "keep-traps (still leg): kick, then a trap 1.1 s later that moved to meet the ball, both kept");
        auto merged = hit(off, 12.0f, 800.0f, 0.5f, 0, kickAt, { { trapAt, 4.8f } });
        CHECK(merged.size() == 1, "keep-traps by the gyro window only: that trap merges into the kick");
    }

    // 27. jump landings under 5 g (12/02); nothing under the 3.5 g soft floor is reported
    {
        // a single soft hit of `peak` g along z, gravity on y; gyro x = `atDps` for 30 samples up to contact;
        // `freeFallMs` airborne just before it; nothing after it (no vibration)
        auto soft = [&](const DetectorParams& params, float peak, float atDps, uint32_t freeFallMs) {
            Detector det(params);
            uint32_t ff = freeFallMs * fs / 1000;
            std::vector<DetectedEvent> out;
            for (uint32_t i = 0; i < 12 * fs; i++)
            {
                ImuSample sample = {};
                sample.tMs = i * 1000 / fs;
                sample.accelG[1] = 1.0f;
                int d = (int)i - (int)kickAt;
                if (ff > 0 && d < -5 && d >= -5 - (int)ff) sample.accelG[1] = 0.0f;
                if (d >= -2 && d <= 2) sample.accelG[2] = -peak * (d == 0 ? 1.0f : (d == -1 || d == 1 ? 0.8f : 0.5f));
                if (d >= -30 && d <= -1) sample.gyroDps[0] = atDps;
                det.feed(sample);
                DetectedEvent e;
                while (det.popEvent(e)) out.push_back(e);
            }
            det.flush();
            DetectedEvent e;
            while (det.popEvent(e)) out.push_back(e);
            return out;
        };
        DetectorParams on = DetectorParams::fromConfig();
        on.useStillLegRule = true;

        // 3.2 g of accel along z is ~2.4 g once gravity (on y) is taken off
        auto still = soft(on, 3.2f, 50.0f, 0);
        CHECK(still.empty(), "still leg, cushioned, 2.4 g (under the 3.5 g floor): not reported");
        auto softJump = soft(on, 5.0f, 400.0f, 150);
        CHECK(softJump.size() == 1 && softJump[0].eventClass == EventClass::hardImpact && softJump[0].peakAccelG < 5.0f
                  && softJump[0].flightMs > 100.0f,
              "4 g landing after 150 ms in the air = HARD_IMPACT with a flight time (jump rule now below 5 g)");
    }

    // 28. swing speed (12/05): largest |gyro| from 150 to 10 ms before contact, contact and after left out
    {
        DetectorParams p = DetectorParams::fromConfig();
        Detector det(p);
        std::vector<DetectedEvent> out;
        for (uint32_t i = 0; i < 12 * fs; i++)
        {
            ImuSample sample = {};
            sample.tMs = i * 1000 / fs;
            sample.accelG[1] = 1.0f;
            int d = (int)i - (int)kickAt;
            if (d >= -2 && d <= 2) sample.accelG[2] = -12.0f * (d == 0 ? 1.0f : (d == -1 || d == 1 ? 0.8f : 0.5f));
            if (d >= -30 && d <= -3) sample.gyroDps[0] = 900.0f;  // the swing
            if (d == -15) sample.gyroDps[0] = 1100.0f;            // its fastest moment
            if (d >= 0 && d <= 5) sample.gyroDps[0] = 3000.0f;    // the knock spinning the shin: not swing
            det.feed(sample);
            DetectedEvent e;
            while (det.popEvent(e)) out.push_back(e);
        }
        det.flush();
        DetectedEvent e;
        while (det.popEvent(e)) out.push_back(e);
        CHECK(out.size() == 1 && fabsf(out[0].swingDps - 1100.0f) < 0.5f && out[0].peakGyroDps >= 3000.0f,
              "swing speed = fastest gyro before contact (1100 dps), not the 3000 dps knock after it");
    }

    // 29. running-step filter (12/11): rhythmic hits pushing along the shin are footsteps; the same hits spaced out, or
    // rhythmic hits that strike the shin head-on (a kick after a run-up), are still reported
    {
        // hits every gapMs from 3 s to 11 s, 8 g along `axis` (1 = along the shin, 2 = head-on), the leg swinging through contact
        auto run = [&](bool filter, uint32_t gapMs, int axis, uint32_t* dropped) {
            DetectorParams p = DetectorParams::fromConfig();
            p.useStrideFilter = filter;
            Detector det(p);
            std::vector<DetectedEvent> out;
            uint32_t gap = gapMs * fs / 1000;
            for (uint32_t i = 0; i < 14 * fs; i++)
            {
                ImuSample sample = {};
                sample.tMs = i * 1000 / fs;
                sample.accelG[1] = 1.0f;
                if (i + gap / 2 >= 3 * fs && i <= 11 * fs)  // from half a gap early, so the first hit has its swing too
                {
                    int d = (int)((i - 3 * fs + gap / 2) % gap) - (int)(gap / 2);
                    float k = d == 0 ? 1.0f : (d == -1 || d == 1 ? 0.8f : (d == -2 || d == 2 ? 0.5f : 0.0f));
                    sample.accelG[axis] += 8.0f * k;
                    if (d >= -30 && d <= 2) sample.gyroDps[0] = 600.0f;
                }
                det.feed(sample);
                DetectedEvent e;
                while (det.popEvent(e)) out.push_back(e);
            }
            det.flush();
            DetectedEvent e;
            while (det.popEvent(e)) out.push_back(e);
            if (dropped) *dropped = det.footstepsDropped();
            return out;
        };
        uint32_t dropped = 0;
        auto jogOff = run(false, 750, 1, nullptr);
        auto jog = run(true, 750, 1, &dropped);
        CHECK(!jogOff.empty() && jog.empty() && dropped == jogOff.size(),
              "jogging: 8 g hits along the shin every 0.75 s are footsteps, none reported (all reported with the filter off)");
        auto spaced = run(true, 3000, 1, nullptr);
        CHECK(spaced.size() == 3, "the same hits 3 s apart are not a rhythm: all 3 reported");
        auto headOn = run(true, 750, 2, &dropped);
        CHECK(!headOn.empty() && dropped == 0, "rhythmic hits striking the shin head-on with the leg swinging are not footsteps");
    }

    printf("\n%s (%d failure%s)\n", failures == 0 ? "ALL PASSED" : "SOME FAILED", failures, failures == 1 ? "" : "s");
    return failures == 0 ? 0 : 1;
}
