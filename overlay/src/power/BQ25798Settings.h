#pragma once
/**
 * Charger settings that can be changed at runtime with text commands sent to the node as a
 * direct message ("bq ichg 1200") and that are kept in flash.
 *
 * Only the values someone changed are stored ("overrides"); everything else follows the
 * firmware's build-flag defaults, so a later firmware with better defaults still applies them.
 *
 * Pure logic, no Arduino / Meshtastic dependencies: parsing, range checks and the flash record
 * format are unit-tested on a PC (tests/test_bq25798.cpp).
 *
 * Remote limits (build flags):
 *   BQ25798_REMOTE_MAX_CHARGE_CURRENT_MA   highest charge current a command may set (default 2000)
 *   BQ25798_REMOTE_MAX_INPUT_CURRENT_MA    highest input current limit a command may set (default 1500,
 *                                          the solar carrier's ILIM resistors cap it at ~1.45 A anyway)
 *
 * Cold charging (see BQ25798Cold.h), build-flag defaults:
 *   BQ25798_COLD_CHARGE        1 = charge slowly below the chip's 0 C cutoff (default 1)
 *   BQ25798_COLD_MIN_C         lowest board temperature to charge at, -20..0 (default -10)
 *   BQ25798_COLD_CHARGE_MA     charge current while cold, 50..300 mA total (default 100)
 *   BQ25798_COLD_CHARGE_MV     charge voltage while cold, 3600..4100 mV per cell (default 4000;
 *                              never above the normal charge voltage)
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifndef BQ25798_REMOTE_MAX_CHARGE_CURRENT_MA
#define BQ25798_REMOTE_MAX_CHARGE_CURRENT_MA 2000
#endif
#ifndef BQ25798_REMOTE_MAX_INPUT_CURRENT_MA
#define BQ25798_REMOTE_MAX_INPUT_CURRENT_MA 1500
#endif
#ifndef BQ25798_COLD_CHARGE
#define BQ25798_COLD_CHARGE 1
#endif
#ifndef BQ25798_COLD_MIN_C
#define BQ25798_COLD_MIN_C -10
#endif
#ifndef BQ25798_COLD_CHARGE_MA
#define BQ25798_COLD_CHARGE_MA 100
#endif
#ifndef BQ25798_COLD_CHARGE_MV
#define BQ25798_COLD_CHARGE_MV 4000
#endif
static_assert(BQ25798_COLD_MIN_C >= -20 && BQ25798_COLD_MIN_C <= 0, "BQ25798_COLD_MIN_C must be -20..0");
static_assert(BQ25798_COLD_CHARGE_MA >= 50 && BQ25798_COLD_CHARGE_MA <= 300, "BQ25798_COLD_CHARGE_MA must be 50..300");
static_assert(BQ25798_COLD_CHARGE_MV >= 3600 && BQ25798_COLD_CHARGE_MV <= 4100,
              "BQ25798_COLD_CHARGE_MV must be 3600..4100 (per cell)");

namespace bq25798
{

/// The settings that commands can change. 0 = leave the chip at its hardware (PROG) default.
struct Settings {
    uint16_t chargeVoltageMv = 0; // VREG
    uint16_t chargeCurrentMa = 0; // ICHG
    uint16_t inputCurrentMa = 0;  // IINDPM
    uint16_t minSystemMv = 0;     // VSYSMIN
    bool mppt = true;
    // Cold charging (BQ25798Cold.h)
    bool coldCharge = BQ25798_COLD_CHARGE;
    int8_t coldMinC = BQ25798_COLD_MIN_C;
    uint16_t coldChargeMa = BQ25798_COLD_CHARGE_MA;
    uint16_t coldChargeMvPerCell = BQ25798_COLD_CHARGE_MV;
    // The chip's JEITA behaviour, as register codes (Config in BQ25798.h); defaults = chip defaults
    uint8_t tsCool = 1;     // 10 C
    uint8_t tsWarm = 1;     // 45 C
    uint8_t jeitaIsetC = 1; // 20 % below tsCool
    uint8_t jeitaIsetH = 3; // 100 % above tsWarm
    uint8_t jeitaVset = 3;  // VREG - 400 mV above tsWarm
};

/// Which settings were changed by command (bit per field) and their values.
namespace field
{
constexpr uint16_t kChargeVoltage = 0x0001;
constexpr uint16_t kChargeCurrent = 0x0002;
constexpr uint16_t kInputCurrent = 0x0004;
constexpr uint16_t kMinSystem = 0x0008;
constexpr uint16_t kMppt = 0x0010;
constexpr uint16_t kColdCharge = 0x0020;
constexpr uint16_t kColdMin = 0x0040;
constexpr uint16_t kColdCurrent = 0x0080;
constexpr uint16_t kColdVoltage = 0x0100;
constexpr uint16_t kTsCool = 0x0200;
constexpr uint16_t kTsWarm = 0x0400;
constexpr uint16_t kJeitaCool = 0x0800;
constexpr uint16_t kJeitaWarmCurrent = 0x1000;
constexpr uint16_t kJeitaWarmVoltage = 0x2000;
constexpr uint16_t kAllV1 = 0x001F; // fields of a version-1 flash record
constexpr uint16_t kAll = 0x3FFF;
} // namespace field

struct Overrides {
    uint16_t mask = 0; // field::k* bits
    Settings values;
};

/// The settings in force: the overridden fields from `o`, the rest from `defaults`.
inline Settings effectiveSettings(const Settings &defaults, const Overrides &o)
{
    Settings s = defaults;
    if (o.mask & field::kChargeVoltage)
        s.chargeVoltageMv = o.values.chargeVoltageMv;
    if (o.mask & field::kChargeCurrent)
        s.chargeCurrentMa = o.values.chargeCurrentMa;
    if (o.mask & field::kInputCurrent)
        s.inputCurrentMa = o.values.inputCurrentMa;
    if (o.mask & field::kMinSystem)
        s.minSystemMv = o.values.minSystemMv;
    if (o.mask & field::kMppt)
        s.mppt = o.values.mppt;
    if (o.mask & field::kColdCharge)
        s.coldCharge = o.values.coldCharge;
    if (o.mask & field::kColdMin)
        s.coldMinC = o.values.coldMinC;
    if (o.mask & field::kColdCurrent)
        s.coldChargeMa = o.values.coldChargeMa;
    if (o.mask & field::kColdVoltage)
        s.coldChargeMvPerCell = o.values.coldChargeMvPerCell;
    if (o.mask & field::kTsCool)
        s.tsCool = o.values.tsCool;
    if (o.mask & field::kTsWarm)
        s.tsWarm = o.values.tsWarm;
    if (o.mask & field::kJeitaCool)
        s.jeitaIsetC = o.values.jeitaIsetC;
    if (o.mask & field::kJeitaWarmCurrent)
        s.jeitaIsetH = o.values.jeitaIsetH;
    if (o.mask & field::kJeitaWarmVoltage)
        s.jeitaVset = o.values.jeitaVset;
    return s;
}

/// Allowed range for a value set by command. `cells` = series cells (from the PROG pin).
struct Range {
    uint16_t lo;
    uint16_t hi;
    bool contains(uint32_t v) const { return v >= lo && v <= hi; }
};

/// 3.5..4.2 V per cell: covers LiFePO4 (3.6 V) and gentler Li-ion (4.0-4.1 V), never above 4.2 V
/// (the driver itself refuses anything above 4.4 V/cell, whatever the source).
inline Range chargeVoltageRange(uint8_t cells)
{
    return {(uint16_t)(3500u * cells), (uint16_t)(4200u * cells)};
}
inline Range chargeCurrentRange()
{
    return {100, (uint16_t)BQ25798_REMOTE_MAX_CHARGE_CURRENT_MA};
}
inline Range inputCurrentRange()
{
    return {100, (uint16_t)BQ25798_REMOTE_MAX_INPUT_CURRENT_MA};
}
/// The chip sets VSYSMIN in 250 mV steps from 2.5 V; 3.0..3.7 V per cell keeps the XIAO powered.
inline Range minSystemRange(uint8_t cells)
{
    return {(uint16_t)(3000u * cells), (uint16_t)(3700u * cells)};
}

/// Cold charging limits. Never below -20 C (kColdFloorC in BQ25798Cold.h).
constexpr int8_t kColdMinLowestC = -20;
constexpr int8_t kColdMinHighestC = 0;
inline Range coldCurrentRange()
{
    return {50, 300};
}
inline Range coldVoltageRange() // per cell
{
    return {3600, 4100};
}

/// JEITA register codes <-> what they mean (BQ25798 SLUSDV2C REG0x17 / REG0x18)
inline int tsCoolC(uint8_t code) { return 5 + 5 * (code & 3); }   // 5/10/15/20 C
inline int tsWarmC(uint8_t code) { return 40 + 5 * (code & 3); }  // 40/45/50/55 C
inline int jeitaPercent(uint8_t code)                             // 0 = charging suspended
{
    static const int pct[4] = {0, 20, 40, 100};
    return pct[code & 3];
}
inline int jeitaVoltageDropMv(uint8_t code) // -1 = charging suspended
{
    static const int drop[8] = {-1, 800, 600, 400, 300, 200, 100, 0};
    return drop[code & 7];
}

/// True if the overridden values are all allowed (used for values loaded from flash).
inline bool overridesValid(const Overrides &o, uint8_t cells)
{
    if (o.mask & ~field::kAll)
        return false;
    if ((o.mask & field::kChargeVoltage) && !chargeVoltageRange(cells).contains(o.values.chargeVoltageMv))
        return false;
    if ((o.mask & field::kChargeCurrent) && !chargeCurrentRange().contains(o.values.chargeCurrentMa))
        return false;
    if ((o.mask & field::kInputCurrent) && !inputCurrentRange().contains(o.values.inputCurrentMa))
        return false;
    if ((o.mask & field::kMinSystem) && !minSystemRange(cells).contains(o.values.minSystemMv))
        return false;
    if ((o.mask & field::kColdMin) && (o.values.coldMinC < kColdMinLowestC || o.values.coldMinC > kColdMinHighestC))
        return false;
    if ((o.mask & field::kColdCurrent) && !coldCurrentRange().contains(o.values.coldChargeMa))
        return false;
    if ((o.mask & field::kColdVoltage) && !coldVoltageRange().contains(o.values.coldChargeMvPerCell))
        return false;
    if (((o.mask & field::kTsCool) && o.values.tsCool > 3) || ((o.mask & field::kTsWarm) && o.values.tsWarm > 3) ||
        ((o.mask & field::kJeitaCool) && o.values.jeitaIsetC > 3) ||
        ((o.mask & field::kJeitaWarmCurrent) && o.values.jeitaIsetH > 3) ||
        ((o.mask & field::kJeitaWarmVoltage) && o.values.jeitaVset > 7))
        return false;
    return true;
}

// ---------------------------------------------------------------------------------------
// Flash record, version 2 (28 bytes, little-endian):
//   0 magic "BQ98" | 4 version | 5 mask (u16) | 7 flags: bit0 mppt, bit1 cold charge
//   8 vreg | 10 ichg | 12 iin | 14 vsysmin | 16 cold mA | 18 cold mV per cell   (u16 each)
//   20 cold min C (int8) | 21 TS_COOL | 22 TS_WARM | 23 JEITA_ISETC | 24 JEITA_ISETH | 25 JEITA_VSET
//   26 Fletcher-16 of bytes 0..25
// Version 1 (18 bytes: magic, version, mask u8, mppt, reserved, 4 x u16, Fletcher-16) is still read.
// ---------------------------------------------------------------------------------------
constexpr uint32_t kSettingsMagic = 0x38395142; // "BQ98"
constexpr uint8_t kSettingsVersion = 2;
constexpr size_t kSettingsRecordSize = 28;
constexpr size_t kSettingsRecordSizeV1 = 18;

inline uint16_t fletcher16(const uint8_t *d, size_t n)
{
    uint16_t a = 0, b = 0;
    for (size_t i = 0; i < n; i++) {
        a = (uint16_t)((a + d[i]) % 255);
        b = (uint16_t)((b + a) % 255);
    }
    return (uint16_t)((b << 8) | a);
}

inline void encodeOverrides(const Overrides &o, uint8_t out[kSettingsRecordSize])
{
    auto put16 = [&](size_t at, uint16_t v) {
        out[at] = (uint8_t)(v & 0xFF);
        out[at + 1] = (uint8_t)(v >> 8);
    };
    out[0] = (uint8_t)(kSettingsMagic & 0xFF);
    out[1] = (uint8_t)((kSettingsMagic >> 8) & 0xFF);
    out[2] = (uint8_t)((kSettingsMagic >> 16) & 0xFF);
    out[3] = (uint8_t)(kSettingsMagic >> 24);
    out[4] = kSettingsVersion;
    put16(5, o.mask);
    out[7] = (uint8_t)((o.values.mppt ? 1 : 0) | (o.values.coldCharge ? 2 : 0));
    put16(8, o.values.chargeVoltageMv);
    put16(10, o.values.chargeCurrentMa);
    put16(12, o.values.inputCurrentMa);
    put16(14, o.values.minSystemMv);
    put16(16, o.values.coldChargeMa);
    put16(18, o.values.coldChargeMvPerCell);
    out[20] = (uint8_t)o.values.coldMinC;
    out[21] = o.values.tsCool;
    out[22] = o.values.tsWarm;
    out[23] = o.values.jeitaIsetC;
    out[24] = o.values.jeitaIsetH;
    out[25] = o.values.jeitaVset;
    put16(26, fletcher16(out, 26));
}

/// False (and `o` untouched) for a short, corrupt, foreign or out-of-range record.
inline bool decodeOverrides(const uint8_t *in, size_t len, uint8_t cells, Overrides &o)
{
    if (len < 5)
        return false;
    auto get16 = [&](size_t at) { return (uint16_t)(in[at] | (in[at + 1] << 8)); };
    const uint32_t magic = (uint32_t)in[0] | ((uint32_t)in[1] << 8) | ((uint32_t)in[2] << 16) | ((uint32_t)in[3] << 24);
    if (magic != kSettingsMagic)
        return false;
    Overrides r;
    if (in[4] == 1 && len == kSettingsRecordSizeV1) {
        if (in[6] > 1 || get16(16) != fletcher16(in, 16) || (in[5] & ~field::kAllV1))
            return false;
        r.mask = in[5];
        r.values.mppt = in[6] == 1;
        r.values.chargeVoltageMv = get16(8);
        r.values.chargeCurrentMa = get16(10);
        r.values.inputCurrentMa = get16(12);
        r.values.minSystemMv = get16(14);
    } else if (in[4] == kSettingsVersion && len == kSettingsRecordSize) {
        if (in[7] > 3 || get16(26) != fletcher16(in, 26))
            return false;
        r.mask = get16(5);
        r.values.mppt = in[7] & 1;
        r.values.coldCharge = in[7] & 2;
        r.values.chargeVoltageMv = get16(8);
        r.values.chargeCurrentMa = get16(10);
        r.values.inputCurrentMa = get16(12);
        r.values.minSystemMv = get16(14);
        r.values.coldChargeMa = get16(16);
        r.values.coldChargeMvPerCell = get16(18);
        r.values.coldMinC = (int8_t)in[20];
        r.values.tsCool = in[21];
        r.values.tsWarm = in[22];
        r.values.jeitaIsetC = in[23];
        r.values.jeitaIsetH = in[24];
        r.values.jeitaVset = in[25];
    } else {
        return false;
    }
    if (!overridesValid(r, cells))
        return false;
    o = r;
    return true;
}

// ---------------------------------------------------------------------------------------
// Text commands
// ---------------------------------------------------------------------------------------

/// "bq" or "/bq" (any case, leading spaces allowed) followed by a space or the end of the text.
inline bool isCommandText(const char *text)
{
    if (!text)
        return false;
    while (*text == ' ' || *text == '\t')
        text++;
    if (*text == '/')
        text++;
    if ((text[0] != 'b' && text[0] != 'B') || (text[1] != 'q' && text[1] != 'Q'))
        return false;
    const char c = text[2];
    return c == '\0' || c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

enum class Action : uint8_t {
    NotCommand, // not addressed to us, let other modules have it
    Help,
    HelpTemp, // the temperature commands
    Status,
    Temp,    // temperature, cold charging and JEITA settings
    Version, // which solar build is running
    Set,   // `next` holds the new overrides
    Reset, // `next` is empty: back to the firmware defaults
    Error, // `message` says why
};

struct Command {
    Action action = Action::NotCommand;
    Overrides next;
    char message[72] = {0}; // what changed (Set) or what is wrong (Error)
};

constexpr const char *kHelpText = "bq status | temp | version | reset | ichg <mA> | vreg <mV> | iin <mA> | vsysmin <mV> | "
                                  "mppt on|off. Temperature: bq help temp. A value can also be 'default'. * = changed by command";
constexpr const char *kHelpTempText = "bq temp | cold on|off | coldmin <-20..0 C> | coldma <50-300> | coldmv <3600-4100/cell> | "
                                      "tscool 5|10|15|20 | tswarm 40|45|50|55 | jeitac|jeitah 0|20|40|100 % | "
                                      "jeitav off|800|600|400|300|200|100|0";

namespace detail
{
inline bool sameWord(const char *a, const char *b)
{
    for (; *a && *b; a++, b++) {
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z')
            ca = (char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z')
            cb = (char)(cb - 'A' + 'a');
        if (ca != cb)
            return false;
    }
    return *a == *b;
}

/// "1200", "1200ma", "4100mv", "4.1v", "1.2a" -> milli-units. `unit` is 'v' or 'a'.
inline bool parseMilli(const char *s, char unit, uint32_t &out)
{
    uint32_t whole = 0, frac = 0, fracDigits = 0;
    bool any = false, dot = false;
    for (; (*s >= '0' && *s <= '9') || (*s == '.' && !dot); s++) {
        if (*s == '.') {
            dot = true;
            continue;
        }
        any = true;
        if (dot) {
            if (fracDigits < 3) {
                frac = frac * 10 + (uint32_t)(*s - '0');
                fracDigits++;
            }
        } else {
            whole = whole * 10 + (uint32_t)(*s - '0');
            if (whole > 100000)
                return false;
        }
    }
    if (!any)
        return false;
    char u0 = s[0] >= 'A' && s[0] <= 'Z' ? (char)(s[0] - 'A' + 'a') : s[0];
    char u1 = s[1] >= 'A' && s[1] <= 'Z' ? (char)(s[1] - 'A' + 'a') : s[1];
    if (u0 == '\0' || (u0 == 'm' && u1 == unit && s[2] == '\0')) {
        if (dot)
            return false; // "1.5" or "1.5ma": ambiguous, ask for whole milli-units
        out = whole;
        return true;
    }
    if (u0 == unit && u1 == '\0') {
        while (fracDigits < 3) {
            frac *= 10;
            fracDigits++;
        }
        out = whole * 1000 + frac;
        return true;
    }
    return false;
}

/// "-10", "-10c", "5C" -> -10 / 5. Whole degrees only.
inline bool parseCelsius(const char *s, int &out)
{
    bool neg = false;
    if (*s == '-' || *s == '+') {
        neg = *s == '-';
        s++;
    }
    int v = 0;
    bool any = false;
    for (; *s >= '0' && *s <= '9'; s++) {
        any = true;
        v = v * 10 + (*s - '0');
        if (v > 1000)
            return false;
    }
    if (!any || !(*s == '\0' || ((*s == 'c' || *s == 'C') && s[1] == '\0')))
        return false;
    out = neg ? -v : v;
    return true;
}
} // namespace detail

/// Parse one command. `current` = overrides in force, `defaults` = build-flag defaults.
inline Command parseCommand(const char *text, const Overrides &current, const Settings &defaults, uint8_t cells)
{
    Command cmd;
    if (!isCommandText(text))
        return cmd;

    // Split into at most 4 words (the 4th only to detect extra words)
    char buf[64];
    strncpy(buf, text, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = '\0';
    const char *w[4] = {nullptr, nullptr, nullptr, nullptr};
    int n = 0;
    for (char *p = buf; *p && n < 4;) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
            *p++ = '\0';
        if (!*p)
            break;
        w[n++] = p;
        while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
            p++;
    }
    // w[0] is "bq" or "/bq"
    if (n < 2 || detail::sameWord(w[1], "help") || detail::sameWord(w[1], "?")) {
        if (n == 3 && detail::sameWord(w[2], "temp")) {
            cmd.action = Action::HelpTemp;
        } else if (n > 2) {
            cmd.action = Action::Error;
            snprintf(cmd.message, sizeof(cmd.message), "too many words, send 'bq help'");
        } else {
            cmd.action = Action::Help;
        }
        return cmd;
    }
    if (n > 3) {
        cmd.action = Action::Error;
        snprintf(cmd.message, sizeof(cmd.message), "too many words, send 'bq help'");
        return cmd;
    }
    const char *key = w[1];
    const char *val = n > 2 ? w[2] : nullptr;

    if (detail::sameWord(key, "status") || detail::sameWord(key, "reset") || detail::sameWord(key, "version") ||
        detail::sameWord(key, "temp")) {
        if (val) {
            cmd.action = Action::Error;
            snprintf(cmd.message, sizeof(cmd.message), "'%s' takes no value", key);
            return cmd;
        }
        cmd.action = detail::sameWord(key, "status")    ? Action::Status
                     : detail::sameWord(key, "version") ? Action::Version
                     : detail::sameWord(key, "temp")    ? Action::Temp
                                                        : Action::Reset;
        return cmd;
    }

    struct Numeric {
        const char *name;
        uint16_t bit;
        char unit; // 'v' or 'a'
        Range range;
        uint16_t Settings::*member;
        const char *suffix; // after the unit in replies
    };
    const Numeric numeric[] = {
        {"vreg", field::kChargeVoltage, 'v', chargeVoltageRange(cells), &Settings::chargeVoltageMv, ""},
        {"ichg", field::kChargeCurrent, 'a', chargeCurrentRange(), &Settings::chargeCurrentMa, ""},
        {"iin", field::kInputCurrent, 'a', inputCurrentRange(), &Settings::inputCurrentMa, ""},
        {"vsysmin", field::kMinSystem, 'v', minSystemRange(cells), &Settings::minSystemMv, ""},
        {"coldma", field::kColdCurrent, 'a', coldCurrentRange(), &Settings::coldChargeMa, ""},
        {"coldmv", field::kColdVoltage, 'v', coldVoltageRange(), &Settings::coldChargeMvPerCell, " per cell"},
    };

    // Settings with a fixed list of values, stored as the chip's register code
    struct Option {
        const char *word;
        uint8_t code;
    };
    static const Option coolOpts[] = {{"5", 0}, {"10", 1}, {"15", 2}, {"20", 3}};
    static const Option warmOpts[] = {{"40", 0}, {"45", 1}, {"50", 2}, {"55", 3}};
    static const Option pctOpts[] = {{"0", 0}, {"off", 0}, {"20", 1}, {"40", 2}, {"100", 3}};
    static const Option vOpts[] = {{"off", 0}, {"800", 1}, {"600", 2}, {"400", 3}, {"300", 4},
                                   {"200", 5}, {"100", 6}, {"0", 7}};
    struct Choice {
        const char *name;
        uint16_t bit;
        uint8_t Settings::*member;
        const Option *opts;
        uint8_t count;
        const char *valuesText; // for the error reply
    };
    const Choice choices[] = {
        {"tscool", field::kTsCool, &Settings::tsCool, coolOpts, 4, "5, 10, 15 or 20 (C)"},
        {"tswarm", field::kTsWarm, &Settings::tsWarm, warmOpts, 4, "40, 45, 50 or 55 (C)"},
        {"jeitac", field::kJeitaCool, &Settings::jeitaIsetC, pctOpts, 5, "0, 20, 40 or 100 (%)"},
        {"jeitah", field::kJeitaWarmCurrent, &Settings::jeitaIsetH, pctOpts, 5, "0, 20, 40 or 100 (%)"},
        {"jeitav", field::kJeitaWarmVoltage, &Settings::jeitaVset, vOpts, 8, "off, 800, 600, 400, 300, 200, 100 or 0 (mV less)"},
    };
    // What a register code means, for the replies
    auto describe = [](const char *name, uint8_t code, char *out, size_t len) {
        if (!strcmp(name, "tscool"))
            snprintf(out, len, "cool below %dC", tsCoolC(code));
        else if (!strcmp(name, "tswarm"))
            snprintf(out, len, "warm above %dC", tsWarmC(code));
        else if (!strcmp(name, "jeitav") && jeitaVoltageDropMv(code) < 0)
            snprintf(out, len, "no charging when warm");
        else if (!strcmp(name, "jeitav"))
            snprintf(out, len, "vreg -%dmV when warm", jeitaVoltageDropMv(code));
        else if (jeitaPercent(code) == 0)
            snprintf(out, len, "no charging when %s", !strcmp(name, "jeitac") ? "cool" : "warm");
        else
            snprintf(out, len, "%d%% current when %s", jeitaPercent(code), !strcmp(name, "jeitac") ? "cool" : "warm");
    };

    cmd.next = current;

    struct OnOff {
        const char *name;
        uint16_t bit;
        bool Settings::*member;
    };
    const OnOff onOffs[] = {{"mppt", field::kMppt, &Settings::mppt}, {"cold", field::kColdCharge, &Settings::coldCharge}};
    for (const auto &f : onOffs) {
        if (!detail::sameWord(key, f.name))
            continue;
        if (val && detail::sameWord(val, "default")) {
            cmd.action = Action::Set;
            cmd.next.mask &= (uint16_t)~f.bit;
            snprintf(cmd.message, sizeof(cmd.message), "%s %s (default)", f.name, defaults.*(f.member) ? "on" : "off");
        } else if (val && (detail::sameWord(val, "on") || detail::sameWord(val, "off"))) {
            cmd.action = Action::Set;
            cmd.next.mask |= f.bit;
            cmd.next.values.*(f.member) = detail::sameWord(val, "on");
            snprintf(cmd.message, sizeof(cmd.message), "%s %s", f.name, cmd.next.values.*(f.member) ? "on" : "off");
        } else {
            cmd.action = Action::Error;
            snprintf(cmd.message, sizeof(cmd.message), "%s needs on, off or default", f.name);
        }
        return cmd;
    }

    if (detail::sameWord(key, "coldmin")) {
        int c = 0;
        if (val && detail::sameWord(val, "default")) {
            cmd.action = Action::Set;
            cmd.next.mask &= (uint16_t)~field::kColdMin;
            snprintf(cmd.message, sizeof(cmd.message), "coldmin %dC (default)", (int)defaults.coldMinC);
        } else if (!val || !detail::parseCelsius(val, c)) {
            cmd.action = Action::Error;
            snprintf(cmd.message, sizeof(cmd.message), "coldmin needs whole degrees C, e.g. 'bq coldmin -10'");
        } else if (c < kColdMinLowestC || c > kColdMinHighestC) {
            cmd.action = Action::Error;
            snprintf(cmd.message, sizeof(cmd.message), "coldmin must be %d to %d C", (int)kColdMinLowestC,
                     (int)kColdMinHighestC);
        } else {
            cmd.action = Action::Set;
            cmd.next.mask |= field::kColdMin;
            cmd.next.values.coldMinC = (int8_t)c;
            snprintf(cmd.message, sizeof(cmd.message), "coldmin %dC", c);
        }
        return cmd;
    }

    for (const auto &f : choices) {
        if (!detail::sameWord(key, f.name))
            continue;
        char what[40];
        if (val && detail::sameWord(val, "default")) {
            cmd.action = Action::Set;
            cmd.next.mask &= (uint16_t)~f.bit;
            describe(f.name, defaults.*(f.member), what, sizeof(what));
            snprintf(cmd.message, sizeof(cmd.message), "%s (default)", what);
            return cmd;
        }
        for (uint8_t i = 0; val && i < f.count; i++) {
            if (detail::sameWord(val, f.opts[i].word)) {
                cmd.action = Action::Set;
                cmd.next.mask |= f.bit;
                cmd.next.values.*(f.member) = f.opts[i].code;
                describe(f.name, f.opts[i].code, what, sizeof(what));
                snprintf(cmd.message, sizeof(cmd.message), "%s", what);
                return cmd;
            }
        }
        cmd.action = Action::Error;
        snprintf(cmd.message, sizeof(cmd.message), "%s must be %s", f.name, f.valuesText);
        return cmd;
    }

    for (const auto &f : numeric) {
        if (!detail::sameWord(key, f.name))
            continue;
        const char *unitName = f.unit == 'v' ? "mV" : "mA";
        uint32_t v = 0;
        if (val && detail::sameWord(val, "default")) {
            cmd.action = Action::Set;
            cmd.next.mask &= (uint16_t)~f.bit;
            const uint16_t d = defaults.*(f.member);
            if (d)
                snprintf(cmd.message, sizeof(cmd.message), "%s %u%s%s (default)", f.name, (unsigned)d, unitName, f.suffix);
            else
                snprintf(cmd.message, sizeof(cmd.message), "%s back to the hardware default", f.name);
        } else if (!val || !detail::parseMilli(val, f.unit, v)) {
            cmd.action = Action::Error;
            snprintf(cmd.message, sizeof(cmd.message), "%s needs a value in %s, e.g. 'bq %s %u'", f.name, unitName, f.name,
                     (unsigned)f.range.hi);
        } else if (!f.range.contains(v)) {
            cmd.action = Action::Error;
            snprintf(cmd.message, sizeof(cmd.message), "%s must be %u-%u %s%s", f.name, (unsigned)f.range.lo,
                     (unsigned)f.range.hi, unitName, f.suffix);
        } else {
            cmd.action = Action::Set;
            cmd.next.mask |= f.bit;
            cmd.next.values.*(f.member) = (uint16_t)v;
            snprintf(cmd.message, sizeof(cmd.message), "%s %u%s%s", f.name, (unsigned)v, unitName, f.suffix);
        }
        return cmd;
    }

    cmd.action = Action::Error;
    cmd.next = Overrides();
    snprintf(cmd.message, sizeof(cmd.message), "unknown '%.20s', send 'bq help'", key);
    return cmd;
}

} // namespace bq25798
