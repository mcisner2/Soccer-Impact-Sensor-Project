// packets.h
// Byte-exact encoders for spec section 6. Fields are written one byte at a time, never by copying a struct,
// so compiler padding can't sneak into the wire format.

#pragma once
#include <stdint.h>
#include <stddef.h>
#include "imu.h"

namespace packets
{
    // pkt_type, byte 0 of every packet
    constexpr uint8_t typeStatus = 0x01;
    constexpr uint8_t typeEvent = 0x02;
    constexpr uint8_t typeTelemetry = 0x03;
    constexpr uint8_t typeRaw = 0x04;

    constexpr size_t statusSize = 16;  // 12 until 12/02; bytes 12-15 = player load x 100
    constexpr size_t eventSize = 18;  // 14 until 11/29; byte 14 = impact angle; byte 15 = jump flight time / 4 ms (12/02);
                                      // bytes 16-17 = swing speed in dps (12/05)
    constexpr uint8_t impactAngleUnknown = 255;
    constexpr size_t telemetrySize = 20;
    constexpr size_t rawHeaderSize = 8;
    constexpr size_t rawSampleSize = 14;

    // Control commands (spec 6.1), webpage -> device
    constexpr uint8_t cmdStartCal = 0x01;
    constexpr uint8_t cmdStartSession = 0x02;
    constexpr uint8_t cmdStopSession = 0x03;
    constexpr uint8_t cmdRecal = 0x04;
    constexpr uint8_t cmdRawStreamOn = 0x05;
    constexpr uint8_t cmdRawStreamOff = 0x06;
    constexpr size_t controlSize = 2;

    // Status flags byte (spec 6.2)
    constexpr uint8_t flagCalStale = 0x01;
    constexpr uint8_t flagGpsDegraded = 0x02;
    constexpr uint8_t flagLowBattery = 0x04;
    constexpr uint8_t flagRawStreamOn = 0x08;

    struct StatusFields
    {
        uint8_t state;
        uint8_t errorCode;
        uint8_t flags;
        uint16_t batteryMv;
        int16_t tempDc;
        uint32_t tMs;
        uint32_t playerLoadX100;  // this session's player load x 100 (playerLoad.h); 0 before the first session
    };

    struct EventFields
    {
        uint8_t eventClass;
        uint16_t seq;
        uint32_t tMs;
        uint16_t peakAccelCg;
        uint16_t peakGyroDps;
        uint8_t confidence;
        uint8_t flags;
        uint8_t impactAngleDeg;  // 0-90 deg from head-on (detector.h), impactAngleUnknown = not measured
        uint8_t flight4Ms;       // jump landings: time in the air in 4 ms steps (0-1020 ms); 0 = not a jump
        uint16_t swingDps;       // largest |gyro| 150 to 10 ms before contact; 0 = not measured
    };

    struct TelemetryFields
    {
        uint8_t fixQuality;
        uint16_t seq;
        uint32_t tMs;
        int32_t lat1e7;
        int32_t lon1e7;
        uint16_t speedCms;
        uint8_t satellites;
        uint8_t hdopX10;
    };

    // Each returns bytes written. Caller owns a big enough buffer.
    size_t encodeStatus(const StatusFields& in, uint8_t* out);
    size_t encodeEvent(const EventFields& in, uint8_t* out);
    size_t encodeTelemetry(const TelemetryFields& in, uint8_t* out);
    size_t encodeRawHeader(uint8_t sampleCount, uint16_t seq, uint32_t firstTMs, uint8_t* out);
    size_t encodeRawSample(const RawImuSample& sample, uint8_t* out);
}
