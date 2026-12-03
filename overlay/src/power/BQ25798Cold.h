#pragma once
/**
 * Board temperature from the BQ25798's TS pin, and the "cold charge" decision.
 *
 * Pure logic, no Arduino / Meshtastic dependencies (unit-tested in tests/test_bq25798.cpp).
 *
 * TS network (solar carrier board, HANDOFF.md): REGN -- R7 5.1 k -- TS -- (R8 30 k || NTC) -- GND,
 * NTC 10 k at 25 C, B = 3380 (TH1). It sits on the board, so this is the board temperature, close
 * to but not the same as the cells' temperature. The chip reports TS as % of REGN.
 *
 * Cold charge: on its own the chip stops charging when TS rises above VT1 (73.3 % of REGN, about
 * +1.6 C with this network) and only resumes below 72.0 % (about +4.3 C). With cold charge on,
 * the firmware takes over between `coldMinC` and a little above that cutoff: it tells the chip to
 * ignore TS (TS_IGNORE) and charges with a small current to a lower voltage instead. Hot
 * protection is never touched: cold mode only runs below kColdExitC.
 *
 * Build flags for the board network (only needed for a different board):
 *   BQ25798_TS_R_TOP_OHM     REGN-to-TS resistor (default 5100)
 *   BQ25798_TS_R_PAR_OHM     resistor in parallel with the NTC (default 30000)
 *   BQ25798_NTC_R25_OHM      NTC resistance at 25 C (default 10000)
 *   BQ25798_NTC_BETA         NTC B value (default 3380)
 */

#include <math.h>
#include <stdint.h>

#ifndef BQ25798_TS_R_TOP_OHM
#define BQ25798_TS_R_TOP_OHM 5100
#endif
#ifndef BQ25798_TS_R_PAR_OHM
#define BQ25798_TS_R_PAR_OHM 30000
#endif
#ifndef BQ25798_NTC_R25_OHM
#define BQ25798_NTC_R25_OHM 10000
#endif
#ifndef BQ25798_NTC_BETA
#define BQ25798_NTC_BETA 3380
#endif

namespace bq25798
{

struct NtcNetwork {
    float rTop = BQ25798_TS_R_TOP_OHM;
    float rParallel = BQ25798_TS_R_PAR_OHM;
    float r25 = BQ25798_NTC_R25_OHM;
    float beta = BQ25798_NTC_BETA;
};

/// TS reading (% of REGN) -> degrees C. False if the reading can't be a working NTC: shorted or
/// open thermistor, TS not measured (0 %), or a temperature outside -40..+125 C. Callers must then
/// treat the temperature as unknown.
inline bool tsPercentToCelsius(float pct, float &celsius, const NtcNetwork &n = NtcNetwork())
{
    if (!(pct > 1.0f && pct < 99.0f)) // also rejects NaN
        return false;
    const float rLow = n.rTop * pct / (100.0f - pct); // R_par || R_ntc
    if (rLow >= n.rParallel * 0.995f)
        return false; // open NTC: only the parallel resistor is left
    const float rNtc = 1.0f / (1.0f / rLow - 1.0f / n.rParallel);
    const float kelvin = 1.0f / (1.0f / 298.15f + logf(rNtc / n.r25) / n.beta);
    const float c = kelvin - 273.15f;
    if (!(c >= -40.0f && c <= 125.0f))
        return false;
    celsius = c;
    return true;
}

/// Cold mode starts below kColdEnterC (just above the chip's own cutoff, so charging continues
/// without a gap) and ends above kColdExitC (above the chip's resume point, where its JEITA cool
/// band takes over) or below the user's lower limit. kColdMinHysteresisC keeps it from toggling
/// at that lower limit.
constexpr float kColdEnterC = 2.0f;
constexpr float kColdExitC = 5.0f;
constexpr float kColdMinHysteresisC = 1.0f;
/// Never charge below this, whatever the settings say (the "coldmin" command can't go lower)
constexpr int8_t kColdFloorC = -20;

struct ColdInputs {
    bool enabled = false;      // the "cold" setting
    bool inputPresent = false; // solar/USB input present: nothing to charge from otherwise
    bool tempValid = false;    // tsPercentToCelsius() succeeded
    float tempC = 0;
    int8_t coldMinC = -10;     // lowest temperature to charge at
};

/// Whether cold mode should be on after this reading, given whether it is on now.
inline bool nextColdActive(bool activeNow, const ColdInputs &in)
{
    if (!in.enabled || !in.inputPresent || !in.tempValid)
        return false; // fail safe: the chip's own JEITA protection decides
    const float minC = in.coldMinC < kColdFloorC ? (float)kColdFloorC : (float)in.coldMinC;
    if (activeNow)
        return in.tempC >= minC && in.tempC <= kColdExitC;
    return in.tempC >= minC + kColdMinHysteresisC && in.tempC < kColdEnterC;
}

} // namespace bq25798
