// playerLoad.h
// Player load: how much the shin is shaken about over a session. The sum of the change in the accel vector from one
// sample to the next, in g, divided by 100 (the usual "PlayerLoad" form). Sample-to-sample changes under
// config::loadDeadBandG are left out: they are sensor noise (a still board otherwise collects ~1 unit a minute).
// Measured on the shin at 220 Hz, so the numbers are NOT comparable with trunk-worn GPS vests. Header-only, no Arduino
// calls, so it also builds in the host tests.

#pragma once
#include <math.h>
#include <stdint.h>
#include "config.h"

class PlayerLoad
{
    public:
        void reset()
        {
            sumMilliG = 0;
            havePrevious = false;
        }

        void add(const float accelG[3])
        {
            if (havePrevious)
            {
                float dx = accelG[0] - previous[0], dy = accelG[1] - previous[1], dz = accelG[2] - previous[2];
                float change = sqrtf(dx * dx + dy * dy + dz * dz);
                if (change >= config::loadDeadBandG)
                {
                    sumMilliG += (uint32_t)(change * 1000.0f + 0.5f);
                }
            }
            for (int axis = 0; axis < 3; axis++) previous[axis] = accelG[axis];
            havePrevious = true;
        }

        // load units x 100 for the status packet (sum of changes in g / 100, times 100 = sum in g)
        uint32_t loadX100() const { return sumMilliG / 1000; }
        float load() const { return sumMilliG / 100000.0f; }

    private:
        uint32_t sumMilliG = 0;  // overflows after ~4 million g of change, far beyond a match (~1500 g)
        float previous[3] = { 0.0f, 0.0f, 0.0f };
        bool havePrevious = false;
};
