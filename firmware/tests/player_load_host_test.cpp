// player_load_host_test.cpp
// g++ -std=c++17 -Wall -Wextra -I. tests/player_load_host_test.cpp -o load_test && ./load_test
#include <cmath>
#include <cstdio>
#include "playerLoad.h"

int failures = 0;
#define CHECK(cond, msg) do { if (cond) printf("ok:   %s\n", msg); else { printf("FAIL: %s (line %d)\n", msg, __LINE__); failures++; } } while (0)

int main()
{
    PlayerLoad load;
    float a[3] = { 0.0f, 1.0f, 0.0f };

    // still board with sensor noise (+-0.005 g): nothing counts
    load.reset();
    for (int i = 0; i < 220 * 60; i++)
    {
        a[0] = (i % 2 ? 0.005f : -0.005f);
        load.add(a);
    }
    CHECK(load.loadX100() == 0, "a still board with noise collects no load over a minute");

    // a step of 1 g on one axis, then back: 2 g of change = 0.02 load units
    load.reset();
    float b[3] = { 0.0f, 1.0f, 0.0f };
    load.add(b);
    b[2] = 1.0f;
    load.add(b);
    b[2] = 0.0f;
    load.add(b);
    CHECK(load.loadX100() == 2 && fabsf(load.load() - 0.02f) < 1e-4f, "two 1 g changes = 0.02 load units");

    // the first sample after a reset has nothing to compare with
    load.reset();
    float c[3] = { 5.0f, 5.0f, 5.0f };
    load.add(c);
    CHECK(load.loadX100() == 0, "the first sample after reset adds nothing");

    // one minute of 2 Hz swinging, 3 g amplitude: in the range seen in the 11/29 to 12/02 sessions (6 to 15 a minute)
    load.reset();
    for (int i = 0; i < 220 * 60; i++)
    {
        float v[3] = { 3.0f * sinf(2.0f * 3.14159265f * 2.0f * i / 220.0f), 1.0f, 0.0f };
        load.add(v);
    }
    CHECK(load.load() > 5.0f && load.load() < 20.0f, "a minute of steady swinging lands in the range seen in real sessions");

    printf(failures ? "SOME FAILED\n" : "ALL PASSED\n");
    return failures;
}
