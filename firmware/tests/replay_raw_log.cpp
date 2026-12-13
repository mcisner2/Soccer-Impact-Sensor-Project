// replay_raw_log.cpp
// Runs a raw IMU log from the dashboard (backend/raw_logs/raw_*.txt, saved with server.py --raw-log) through the
// firmware detector on a laptop in five modes (peak g only; + impact angle; kick score; kick score + still-leg rule;
// + running-step filter), and scores
// it against the labeled CSV the
// /live page downloads for the same session.
//
//   g++ -std=c++17 -O2 -I. detector.cpp tests/replay_raw_log.cpp -o replay
//   ./replay ../dashboard/shot_meter_dashboard/backend/raw_logs/raw_20261129_223115.txt live_test_events_....csv
//
// Truth per event: the CSV's "truth" column when it is filled in; otherwise the detected class when "wrong" is 0, and
// for an old-style wrong mark, KICK <-> PASS swapped (anything else marked wrong is left out as unknown).
// Gyro bias: the raw log is taken before calibration, so the bias is the mean over the stillest 2 s of the log.
// Events are matched to the live run by time (within 60 ms). Uses the current config.h for everything else.

#include "detector.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace
{
    struct Label
    {
        long tMs;
        std::string detected;
        std::string truth;  // empty = unknown
    };

    const char* className(EventClass c)
    {
        switch (c)
        {
            case EventClass::kick: return "KICK";
            case EventClass::pass: return "PASS";
            case EventClass::trap: return "TRAP";
            case EventClass::hardImpact: return "HARD_IMPACT";
            default: return "UNKNOWN";
        }
    }

    std::vector<std::string> splitCsv(const char* line)
    {
        std::vector<std::string> out(1);
        for (const char* p = line; *p && *p != '\n' && *p != '\r'; p++)
        {
            if (*p == ',') out.emplace_back();
            else out.back() += *p;
        }
        return out;
    }

    bool readRaw(const char* path, std::vector<ImuSample>& samples)
    {
        FILE* f = fopen(path, "r");
        if (!f) return false;
        char line[512];
        while (fgets(line, sizeof line, f))
        {
            if (line[0] == '#' || line[0] == 't') continue;  // comments, gap notes, header
            double c[16];
            char* p = line;
            int n = 0;
            for (; n < 16; n++)
            {
                char* end = nullptr;
                c[n] = strtod(p, &end);
                if (end == p) break;
                p = end;
            }
            if (n < 16) continue;
            ImuSample s = {};
            s.tMs = (uint32_t)c[0];
            for (int a = 0; a < 3; a++)
            {
                s.accelG[a] = (float)c[9 + a];
                s.gyroDps[a] = (float)c[12 + a];
            }
            s.tempC = (float)c[15];
            samples.push_back(s);
        }
        fclose(f);
        return true;
    }

    bool readLabels(const char* path, std::vector<Label>& labels)
    {
        FILE* f = fopen(path, "r");
        if (!f) return false;
        char line[1024];
        if (!fgets(line, sizeof line, f)) { fclose(f); return false; }
        std::vector<std::string> header = splitCsv(line);
        auto col = [&](const char* name) {
            for (size_t i = 0; i < header.size(); i++) if (header[i] == name) return (int)i;
            return -1;
        };
        int tCol = col("t_ms"), nameCol = col("name"), wrongCol = col("wrong"), truthCol = col("truth");
        if (tCol < 0 || nameCol < 0 || wrongCol < 0) { fclose(f); return false; }
        while (fgets(line, sizeof line, f))
        {
            std::vector<std::string> v = splitCsv(line);
            if ((int)v.size() <= wrongCol) continue;
            Label l;
            l.tMs = atol(v[tCol].c_str());
            l.detected = v[nameCol];
            bool wrong = v[wrongCol] == "1";
            if (truthCol >= 0 && (int)v.size() > truthCol && !v[truthCol].empty()) l.truth = v[truthCol];
            else if (!wrong) l.truth = l.detected;
            else if (l.detected == "KICK") l.truth = "PASS";
            else if (l.detected == "PASS") l.truth = "KICK";
            labels.push_back(l);
        }
        fclose(f);
        return true;
    }
}

int main(int argc, char** argv)
{
    if (argc < 3)
    {
        fprintf(stderr, "usage: %s raw_log.txt live_test_events.csv\n", argv[0]);
        return 2;
    }
    std::vector<ImuSample> samples;
    std::vector<Label> labels;
    if (!readRaw(argv[1], samples) || samples.empty()) { fprintf(stderr, "cannot read %s\n", argv[1]); return 2; }
    if (!readLabels(argv[2], labels)) { fprintf(stderr, "cannot read %s\n", argv[2]); return 2; }

    // gyro bias: mean over the 2 s window with the smallest per-axis spread
    const size_t w = 2 * config::imuOdrHz;
    size_t bestStart = 0;
    double bestSpread = 1e9;
    for (size_t i = 0; i + w < samples.size(); i += w / 4)
    {
        double spread = 0.0;
        for (int a = 0; a < 3; a++)
        {
            double m = 0.0, q = 0.0;
            for (size_t j = i; j < i + w; j++) { m += samples[j].gyroDps[a]; q += samples[j].gyroDps[a] * samples[j].gyroDps[a]; }
            m /= w;
            spread = fmax(spread, sqrt(fmax(q / w - m * m, 0.0)));
        }
        if (spread < bestSpread) { bestSpread = spread; bestStart = i; }
    }
    float bias[3] = { 0.0f, 0.0f, 0.0f };
    for (int a = 0; a < 3; a++)
    {
        for (size_t j = bestStart; j < bestStart + w && j < samples.size(); j++) bias[a] += samples[j].gyroDps[a];
        bias[a] /= (float)w;
    }
    printf("%zu samples, gyro bias %.2f %.2f %.2f dps (spread %.2f), %zu labeled events in the CSV\n",
           samples.size(), bias[0], bias[1], bias[2], bestSpread, labels.size());

    const char* modeNames[5] = { "peak g only (angle off, score off)", "peak g + impact angle (score off)",
                                 "kick score (still-leg off)", "kick score + still-leg rule",
                                 "kick score + still-leg + running-step filter" };
    for (int mode = 0; mode < 5; mode++)
    {
        DetectorParams params = DetectorParams::fromConfig();
        params.useImpactAngle = mode == 1;
        params.useKickScore = mode >= 2;
        params.useStillLegRule = mode >= 3;
        params.keepTrapsStillLeg = mode >= 3;
        params.useStrideFilter = mode == 4;
        Detector det(params);
        std::vector<DetectedEvent> out;
        for (ImuSample s : samples)
        {
            for (int a = 0; a < 3; a++) s.gyroDps[a] -= bias[a];
            det.feed(s);
            DetectedEvent e;
            while (det.popEvent(e)) out.push_back(e);
        }
        det.flush();
        DetectedEvent e;
        while (det.popEvent(e)) out.push_back(e);

        printf("\n=== %s: %zu events, %u footsteps dropped ===\n", modeNames[mode], out.size(), det.footstepsDropped());
        int correct = 0, scored = 0, missing = 0;
        std::map<std::string, std::pair<int, int>> perClass;  // truth -> (correct, total)
        for (const Label& l : labels)
        {
            if (l.truth.empty()) continue;
            scored++;
            perClass[l.truth].second++;
            const DetectedEvent* match = nullptr;
            for (const DetectedEvent& d : out) if (labs((long)d.tMs - l.tMs) <= 60) { match = &d; break; }
            if (!match)
            {
                missing++;
                printf("  t=%7ld %-11s -> not detected (merged into a neighbour?)\n", l.tMs, l.truth.c_str());
                continue;
            }
            bool ok = l.truth == className(match->eventClass);
            correct += ok;
            perClass[l.truth].first += ok;
            if (!ok)
            {
                printf("  t=%7ld %-11s -> %-11s %5.1f g %5.0f dps %5.1f deg score %6.2f\n", l.tMs, l.truth.c_str(),
                       className(match->eventClass), match->peakAccelG, match->peakGyroDps, match->impactAngleDeg, match->kickScore);
            }
        }
        int extra = 0;
        for (const DetectedEvent& d : out)
        {
            bool seen = false;
            for (const Label& l : labels) if (labs((long)d.tMs - l.tMs) <= 60) seen = true;
            if (!seen)
            {
                extra++;
                printf("  t=%7u extra %-11s %5.1f g %5.0f dps %5.1f deg (not in the live run)\n", d.tMs,
                       className(d.eventClass), d.peakAccelG, d.peakGyroDps, d.impactAngleDeg);
            }
        }
        printf("  correct %d/%d labeled (%d not detected), %d extra events\n", correct, scored, missing, extra);
        printf("  by class:");
        for (const auto& c : perClass) printf("  %s %d/%d", c.first.c_str(), c.second.first, c.second.second);
        printf("\n");
    }
    return 0;
}
