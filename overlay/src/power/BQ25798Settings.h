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

namespace bq25798
{

/// The settings that commands can change. 0 = leave the chip at its hardware (PROG) default.
struct Settings {
    uint16_t chargeVoltageMv = 0; // VREG
    uint16_t chargeCurrentMa = 0; // ICHG
    uint16_t inputCurrentMa = 0;  // IINDPM
    uint16_t minSystemMv = 0;     // VSYSMIN
    bool mppt = true;
};

/// Which settings were changed by command (bit per field) and their values.
namespace field
{
constexpr uint8_t kChargeVoltage = 0x01;
constexpr uint8_t kChargeCurrent = 0x02;
constexpr uint8_t kInputCurrent = 0x04;
constexpr uint8_t kMinSystem = 0x08;
constexpr uint8_t kMppt = 0x10;
constexpr uint8_t kAll = 0x1F;
} // namespace field

struct Overrides {
    uint8_t mask = 0; // field::k* bits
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
    return true;
}

// ---------------------------------------------------------------------------------------
// Flash record: magic, version, mask, mppt, reserved, 4 x uint16 (little-endian), Fletcher-16
// ---------------------------------------------------------------------------------------
constexpr uint32_t kSettingsMagic = 0x38395142; // "BQ98"
constexpr uint8_t kSettingsVersion = 1;
constexpr size_t kSettingsRecordSize = 18;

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
    out[5] = o.mask;
    out[6] = o.values.mppt ? 1 : 0;
    out[7] = 0;
    put16(8, o.values.chargeVoltageMv);
    put16(10, o.values.chargeCurrentMa);
    put16(12, o.values.inputCurrentMa);
    put16(14, o.values.minSystemMv);
    put16(16, fletcher16(out, 16));
}

/// False (and `o` untouched) for a short, corrupt, foreign or out-of-range record.
inline bool decodeOverrides(const uint8_t *in, size_t len, uint8_t cells, Overrides &o)
{
    if (len != kSettingsRecordSize)
        return false;
    auto get16 = [&](size_t at) { return (uint16_t)(in[at] | (in[at + 1] << 8)); };
    const uint32_t magic = (uint32_t)in[0] | ((uint32_t)in[1] << 8) | ((uint32_t)in[2] << 16) | ((uint32_t)in[3] << 24);
    if (magic != kSettingsMagic || in[4] != kSettingsVersion || in[6] > 1 || get16(16) != fletcher16(in, 16))
        return false;
    Overrides r;
    r.mask = in[5];
    r.values.mppt = in[6] == 1;
    r.values.chargeVoltageMv = get16(8);
    r.values.chargeCurrentMa = get16(10);
    r.values.inputCurrentMa = get16(12);
    r.values.minSystemMv = get16(14);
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
    Status,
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

constexpr const char *kHelpText = "bq status | bq version | bq reset | bq ichg <mA> | bq vreg <mV> | bq iin <mA> | bq vsysmin <mV> | "
                                  "bq mppt on|off. A value can also be 'default'. * = changed by command";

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
        cmd.action = n > 2 ? Action::Error : Action::Help;
        if (n > 2)
            snprintf(cmd.message, sizeof(cmd.message), "too many words, send 'bq help'");
        return cmd;
    }
    if (n > 3) {
        cmd.action = Action::Error;
        snprintf(cmd.message, sizeof(cmd.message), "too many words, send 'bq help'");
        return cmd;
    }
    const char *key = w[1];
    const char *val = n > 2 ? w[2] : nullptr;

    if (detail::sameWord(key, "status") || detail::sameWord(key, "reset") || detail::sameWord(key, "version")) {
        if (val) {
            cmd.action = Action::Error;
            snprintf(cmd.message, sizeof(cmd.message), "'%s' takes no value", key);
            return cmd;
        }
        cmd.action = detail::sameWord(key, "status")    ? Action::Status
                     : detail::sameWord(key, "version") ? Action::Version
                                                        : Action::Reset;
        return cmd;
    }

    struct Numeric {
        const char *name;
        uint8_t bit;
        char unit; // 'v' or 'a'
        Range range;
        uint16_t Settings::*member;
    };
    const Numeric numeric[] = {
        {"vreg", field::kChargeVoltage, 'v', chargeVoltageRange(cells), &Settings::chargeVoltageMv},
        {"ichg", field::kChargeCurrent, 'a', chargeCurrentRange(), &Settings::chargeCurrentMa},
        {"iin", field::kInputCurrent, 'a', inputCurrentRange(), &Settings::inputCurrentMa},
        {"vsysmin", field::kMinSystem, 'v', minSystemRange(cells), &Settings::minSystemMv},
    };

    cmd.next = current;
    if (detail::sameWord(key, "mppt")) {
        if (!val) {
            cmd.action = Action::Error;
            snprintf(cmd.message, sizeof(cmd.message), "mppt needs on, off or default");
        } else if (detail::sameWord(val, "default")) {
            cmd.action = Action::Set;
            cmd.next.mask &= (uint8_t)~field::kMppt;
            snprintf(cmd.message, sizeof(cmd.message), "mppt %s (default)", defaults.mppt ? "on" : "off");
        } else if (detail::sameWord(val, "on") || detail::sameWord(val, "off")) {
            cmd.action = Action::Set;
            cmd.next.mask |= field::kMppt;
            cmd.next.values.mppt = detail::sameWord(val, "on");
            snprintf(cmd.message, sizeof(cmd.message), "mppt %s", cmd.next.values.mppt ? "on" : "off");
        } else {
            cmd.action = Action::Error;
            snprintf(cmd.message, sizeof(cmd.message), "mppt needs on, off or default");
        }
        return cmd;
    }

    for (const auto &f : numeric) {
        if (!detail::sameWord(key, f.name))
            continue;
        const char *unitName = f.unit == 'v' ? "mV" : "mA";
        uint32_t v = 0;
        if (val && detail::sameWord(val, "default")) {
            cmd.action = Action::Set;
            cmd.next.mask &= (uint8_t)~f.bit;
            const uint16_t d = defaults.*(f.member);
            if (d)
                snprintf(cmd.message, sizeof(cmd.message), "%s %u%s (default)", f.name, (unsigned)d, unitName);
            else
                snprintf(cmd.message, sizeof(cmd.message), "%s back to the hardware default", f.name);
        } else if (!val || !detail::parseMilli(val, f.unit, v)) {
            cmd.action = Action::Error;
            snprintf(cmd.message, sizeof(cmd.message), "%s needs a value in %s, e.g. 'bq %s %u'", f.name, unitName, f.name,
                     (unsigned)f.range.hi);
        } else if (!f.range.contains(v)) {
            cmd.action = Action::Error;
            snprintf(cmd.message, sizeof(cmd.message), "%s must be %u-%u %s", f.name, (unsigned)f.range.lo,
                     (unsigned)f.range.hi, unitName);
        } else {
            cmd.action = Action::Set;
            cmd.next.mask |= f.bit;
            cmd.next.values.*(f.member) = (uint16_t)v;
            snprintf(cmd.message, sizeof(cmd.message), "%s %u%s", f.name, (unsigned)v, unitName);
        }
        return cmd;
    }

    cmd.action = Action::Error;
    cmd.next = Overrides();
    snprintf(cmd.message, sizeof(cmd.message), "unknown '%.20s', send 'bq help'", key);
    return cmd;
}

} // namespace bq25798
