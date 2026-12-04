#pragma once
/**
 * Meshtastic battery-level provider for a TI BQ25798 solar/MPPT charger on the main I2C bus.
 *
 * This file is #included into src/Power.cpp by scripts/apply_overlay.py (it needs the
 * file-local HasBatteryLevel class and `batteryLevel` pointer). It provides
 * bq25798Init(), which Power::setup() calls before falling back to the analog ADC.
 *
 * Everything is detected at runtime: without the charger board the node behaves exactly
 * like stock firmware.
 *
 * It also implements the power-telemetry hooks declared in BQ25798Telemetry.h, so panel,
 * battery and system voltage/current show up as Meshtastic power metrics.
 *
 * Tunables (set with -D build flags; 0 = keep the chip's PROG-pin default):
 *   HAS_BQ25798                       1 = compile the driver in (default on for the XIAO I2C kit)
 *   BQ25798_ADDR                      I2C address (0x6B)
 *   BQ25798_CHARGE_VOLTAGE_MV         battery full voltage, e.g. 4200 (Li-ion) / 3600 (LiFePO4)
 *   BQ25798_CHARGE_CURRENT_MA         max charge current (default 1500 for the solar carrier board,
 *                                     whose PROG resistor gives 1 A; 0 = keep the PROG default)
 *   BQ25798_INPUT_CURRENT_MA          max current taken from the panel
 *   BQ25798_INPUT_VOLTAGE_MV          fixed input voltage limit (only when MPPT is off)
 *   BQ25798_MIN_SYS_MV                minimum system voltage
 *   BQ25798_ENABLE_MPPT               1 = maximum power point tracking (default 1)
 *   BQ25798_IGNORE_TS                 1 = no thermistor fitted (default 0, not recommended)
 *   BQ25798_SHIP_MODE_ON_LOW_BATTERY  1 = ship mode on low battery (default 0). Only for boards with
 *                                     an external ship FET on SDRV; without one it does nothing.
 *   BQ25798_WAIT_FOR_SUN_ON_LOW_BATTERY 1 = on a low-battery shutdown, sleep and check the charger
 *                                     every few minutes; reboot once the battery has recovered
 *                                     (default 1, nRF52 only)
 *   BQ25798_RESUME_MV                 battery voltage that counts as recovered (default 3600)
 *   BQ25798_SUN_CHECK_INTERVAL_MS     how often to check while waiting (default 600000 = 10 min)
 *   BQ25798_COLD_CHECK_INTERVAL_MS    the same while cold charging (default 120000 = 2 min; it must
 *                                     stay well below the charger's 160 s watchdog)
 *   BQ25798_COLD_CHARGE, BQ25798_COLD_MIN_C, BQ25798_COLD_CHARGE_MA, BQ25798_COLD_CHARGE_MV
 *                                     slow charging below 0 C, see BQ25798Settings.h / BQ25798Cold.h
 *   BQ25798_POLL_INTERVAL_MS          how often the chip is read (default 5000)
 *   BQ25798_LOG_INTERVAL_MS           how often a status line is logged (default 60000)
 *
 * Cold charging: below the chip's own 0 C cutoff (and above BQ25798_COLD_MIN_C, -10 C by default)
 * the firmware charges with a small current to a lower voltage while it tells the chip to ignore
 * TS. While it does, the chip's I2C watchdog runs (160 s) and is fed on every poll (a small thread
 * of our own polls at least every 30 s, whatever Meshtastic does); if the firmware hangs, the chip
 * falls back to its defaults, which include "no charging below 0 C". See BQ25798Cold.h.
 *
 * Charge voltage/current, input current, minimum system voltage, MPPT, cold charging and the
 * chip's JEITA temperature behaviour can also be changed
 * at runtime by "bq ..." text commands (modules/BQ25798Module.cpp, BQ25798Settings.h). Changed
 * values are saved to flash and take precedence over the build flags above.
 */

#include "configuration.h"
#if __has_include("power/BQ25798BuildId.h")
#include "power/BQ25798BuildId.h" // written by apply_overlay.py --build-id (CI: short commit id)
#endif
#ifndef BQ25798_BUILD_ID
#define BQ25798_BUILD_ID "local"
#endif
#include "power/BQ25798Remote.h"
#include "power/BQ25798Telemetry.h"

#if !defined(HAS_BQ25798) && defined(SEEED_XIAO_NRF_KIT_I2C)
#define HAS_BQ25798 1
#endif

#if defined(HAS_BQ25798) && HAS_BQ25798 && !defined(HAS_PMU)

#include "Observer.h"
#include "concurrency/OSThread.h"
#include "power/BQ25798.h"
#include "power/BQ25798Cold.h"
#include "power/BQ25798Settings.h"
#include "power/BQ25798Storage.h"
#include "sleep.h"
#include <Wire.h>
#if defined(ARCH_NRF52)
#include <nrf.h>     // NRF_WDT, NVIC_SystemReset
#include <nrf_soc.h> // sd_power_mode_set
#endif

#ifndef BQ25798_ADDR
#define BQ25798_ADDR 0x6B
#endif
#ifndef BQ25798_CHARGE_VOLTAGE_MV
#define BQ25798_CHARGE_VOLTAGE_MV 0
#endif
#ifndef BQ25798_CHARGE_CURRENT_MA
#define BQ25798_CHARGE_CURRENT_MA 1500
#endif
#ifndef BQ25798_INPUT_CURRENT_MA
#define BQ25798_INPUT_CURRENT_MA 0
#endif
#ifndef BQ25798_INPUT_VOLTAGE_MV
#define BQ25798_INPUT_VOLTAGE_MV 0
#endif
#ifndef BQ25798_MIN_SYS_MV
#define BQ25798_MIN_SYS_MV 0
#endif
#ifndef BQ25798_ENABLE_MPPT
#define BQ25798_ENABLE_MPPT 1
#endif
#ifndef BQ25798_IGNORE_TS
#define BQ25798_IGNORE_TS 0
#endif
#ifndef BQ25798_SHIP_MODE_ON_LOW_BATTERY
// Off by default: ship mode only switches an external ship FET on SDRV, and the solar carrier
// board has none, so it would not cut power there.
#define BQ25798_SHIP_MODE_ON_LOW_BATTERY 0
#endif
#ifndef BQ25798_WAIT_FOR_SUN_ON_LOW_BATTERY
#define BQ25798_WAIT_FOR_SUN_ON_LOW_BATTERY 1
#endif
#ifndef BQ25798_RESUME_MV
#define BQ25798_RESUME_MV 3600
#endif
#ifndef BQ25798_SUN_CHECK_INTERVAL_MS
#define BQ25798_SUN_CHECK_INTERVAL_MS 600000
#endif
#ifndef BQ25798_COLD_CHECK_INTERVAL_MS
#define BQ25798_COLD_CHECK_INTERVAL_MS 120000
#endif
static_assert(BQ25798_COLD_CHECK_INTERVAL_MS <= 140000, "cold checks must come well within the 160 s charger watchdog");
#ifndef BQ25798_OWN_POLL_INTERVAL_MS
#define BQ25798_OWN_POLL_INTERVAL_MS 30000
#endif
static_assert(BQ25798_OWN_POLL_INTERVAL_MS <= 60000, "the own poll must feed the 160 s charger watchdog in time");
#ifndef BQ25798_POLL_INTERVAL_MS
#define BQ25798_POLL_INTERVAL_MS 5000
#endif
#ifndef BQ25798_LOG_INTERVAL_MS
#define BQ25798_LOG_INTERVAL_MS 60000
#endif

/// bq25798::Bus on top of Arduino Wire
class BQ25798WireBus : public bq25798::Bus
{
  public:
    explicit BQ25798WireBus(TwoWire &wire) : wire(wire) {}

    bool readRegs(uint8_t addr, uint8_t reg, uint8_t *buf, size_t len) override
    {
        wire.beginTransmission(addr);
        wire.write(reg);
        if (wire.endTransmission() != 0)
            return false;
        if (wire.requestFrom(addr, (uint8_t)len) != len)
            return false;
        for (size_t i = 0; i < len; i++)
            buf[i] = wire.read();
        return true;
    }

    bool writeRegs(uint8_t addr, uint8_t reg, const uint8_t *buf, size_t len) override
    {
        wire.beginTransmission(addr);
        wire.write(reg);
        for (size_t i = 0; i < len; i++)
            wire.write(buf[i]);
        return wire.endTransmission() == 0;
    }

  private:
    TwoWire &wire;
};

class BQ25798BatteryLevel : public HasBatteryLevel
{
  public:
    BQ25798BatteryLevel() : bus(Wire), charger(bus, BQ25798_ADDR) {}

    bool init()
    {
        uint8_t partInfo = 0;
        if (!charger.probe(&partInfo)) {
            LOG_DEBUG("BQ25798 not found at 0x%02x", BQ25798_ADDR);
            return false;
        }
        cells = charger.cellCount();
        LOG_INFO("BQ25798 solar charger found at 0x%02x (part info 0x%02x, %u-cell), solar build %s", BQ25798_ADDR, partInfo,
                 cells, BQ25798_BUILD_ID);
        if (cells == 0)
            return false;
        loadOverrides();
        if (!applyConfig())
            return false;

        // Prime the ADC so the first reading is real
        charger.startAdcConversion();
        delay(150);
        present = true;
        lastPollMs = 0;
        refresh(true);

        deepSleepObserver.observe(&notifyDeepSleep);
        return true;
    }

    int getBatteryPercent() override
    {
        refresh();
        if (!haveReading)
            return -1;
        if (status.chargeState == bq25798::ChargeState::Done)
            return 100;
        static const uint16_t ocv[NUM_OCV_POINTS] = {OCV_ARRAY};
        return bq25798::ocvPercent(meas.vbatMv / NUM_CELLS, ocv, NUM_OCV_POINTS);
    }

    uint16_t getBattVoltage() override
    {
        refresh();
        return haveReading ? meas.vbatMv : 0;
    }

    bool isBatteryConnect() override
    {
        refresh();
        // Only claim a battery once we have a real voltage: reporting 0 mV for a present
        // battery would count towards Meshtastic's low-voltage shutdown.
        return present && haveReading && status.batteryPresent;
    }

    bool isVbusIn() override
    {
        refresh();
        // Power-good rather than just "voltage present": Meshtastic skips its low-battery
        // shutdown while external power is in, and a feeble dusk panel shouldn't block that.
        return present && status.powerGood;
    }

    bool isCharging() override
    {
        refresh();
        return present && bq25798::isChargingState(status.chargeState);
    }

    bool isPresent() const { return present; }

    /// Our own regular poll (BQ25798Poller): Meshtastic only reads the battery now and then, but
    /// cold charging needs the charger's watchdog fed well within 160 s, and must start and stop
    /// on time. Returns the delay until the next call.
    int32_t periodicPoll()
    {
        refresh(); // throttled: no extra I2C traffic if Meshtastic polled a moment ago
        return BQ25798_OWN_POLL_INTERVAL_MS;
    }
    bool isColdCharging() const { return coldActive; }

    /// Run one "bq ..." text command (see BQ25798Settings.h). False if it isn't one, or there is
    /// no charger. Changes are applied immediately and saved to flash.
    bool handleCommand(const char *text, char *reply, size_t len)
    {
        if (!present || !reply || len == 0)
            return false;
        const bq25798::Command cmd = bq25798::parseCommand(text, overrides, defaults, cells);
        char cfgLine[120];

        switch (cmd.action) {
        case bq25798::Action::NotCommand:
            return false;

        case bq25798::Action::Help:
            snprintf(reply, len, "%s", bq25798::kHelpText);
            return true;

        case bq25798::Action::HelpTemp:
            snprintf(reply, len, "%s", bq25798::kHelpTempText);
            return true;

        case bq25798::Action::Temp: {
            refresh(true);
            char band[48];
            formatBand(band, sizeof(band));
            char tempLine[96];
            formatTempSettings(tempLine, sizeof(tempLine));
            if (tempValid)
                snprintf(reply, len, "board %dC (TS %d.%d%%) | %s\n%s", roundC(boardTempC), (int)meas.tsPercent,
                         (int)(meas.tsPercent * 10) % 10, band, tempLine);
            else
                snprintf(reply, len, "board temperature unknown (TS %d%%) | %s\n%s", (int)meas.tsPercent, band, tempLine);
            return true;
        }

        case bq25798::Action::Error:
            snprintf(reply, len, "error: %s", cmd.message);
            return true;

        case bq25798::Action::Version:
            snprintf(reply, len, "solar build %s", BQ25798_BUILD_ID);
            return true;

        case bq25798::Action::Status: {
            refresh(true);
            formatConfigLine(cfgLine, sizeof(cfgLine));
            char band[48];
            formatBand(band, sizeof(band));
            char temp[12] = "?";
            if (tempValid)
                snprintf(temp, sizeof(temp), "%dC", roundC(boardTempC));
            snprintf(reply, len, "bat %umV %+dmA | in %umV %dmA | %s | die %dC | board %s %s%s\n%s", meas.vbatMv, meas.ibatMa,
                     meas.vbusMv, meas.ibusMa, bq25798::chargeStateName(status.chargeState), (int)meas.dieTempC, temp, band,
                     (status.fault0 || status.fault1) ? " | FAULT" : "", cfgLine);
            return true;
        }

        case bq25798::Action::Set:
        case bq25798::Action::Reset: {
            const bq25798::Overrides next = cmd.action == bq25798::Action::Reset ? bq25798::Overrides() : cmd.next;
            const char *problem = changeSettings(next);
            if (problem) {
                snprintf(reply, len, "error: %s", problem);
                return true;
            }
            const bool saved = next.mask ? saveOverrides() : bq25798StorageRemove();
            formatConfigLine(cfgLine, sizeof(cfgLine));
            if (cmd.action == bq25798::Action::Reset)
                snprintf(reply, len, "ok: firmware defaults%s\n%s", saved ? "" : " (flash write FAILED)", cfgLine);
            else
                snprintf(reply, len, "ok: %s, %s\n%s", cmd.message, saved ? "saved" : "NOT saved (flash write failed)",
                         cfgLine);
            LOG_INFO("BQ25798: settings changed by command: %s", cfgLine);
            updateColdMode(haveReading); // e.g. "cold off" while cold charging
            return true;
        }
        }
        return false;
    }

    /// One check while the node is shut down for low battery (see waitForSun()). Returns true
    /// once the battery has read at least BQ25798_RESUME_MV on two checks in a row. Keeps MPPT
    /// on and re-applies the config if the chip reset, so charging stays optimal meanwhile.
    bool sunCheck()
    {
        bool reset = false;
        if (!charger.wasReset(expectedWatchdog(), reset) || !charger.readStatus(status))
            return false;
        if (reset)
            applyConfig();
        if (active.mppt) {
            bool turnedOn = false;
            charger.keepMpptOn(status, turnedOn);
        }
        charger.startAdcConversion();
        delay(150);
        const bool measured = charger.readMeasurements(meas);
        updateColdMode(measured);
        if (coldActive)
            charger.feedWatchdog();
        if (!measured || meas.vbatMv == 0)
            return false;
        if (meas.vbatMv < BQ25798_RESUME_MV) {
            recoveredChecks = 0;
            return false;
        }
        return ++recoveredChecks >= 2;
    }

#if defined(ARCH_NRF52)
    /// Called instead of System OFF after a low-battery shutdown (from variant_shutdown(), when
    /// cpuDeepSleep() has already put the radio to sleep and stopped BLE, Serial and Wire).
    /// On this board the 5V pin stays powered from SYS, so the nRF52840's USB-detect wake never
    /// fires and System OFF would be permanent until someone presses reset. Instead: sleep with
    /// everything off, check the charger every BQ25798_SUN_CHECK_INTERVAL_MS, reboot when the
    /// battery has recovered. Never returns.
    void waitForSun()
    {
        recoveredChecks = 0;
        for (;;) {
            Wire.begin();
            const bool recovered = sunCheck();
            Wire.end();
            if (recovered)
                NVIC_SystemReset();
            // The app watchdog pauses while the CPU sleeps but still counts each check, so feed
            // every channel: nothing else runs any more.
            if (NRF_WDT->RUNSTATUS)
                for (uint32_t ch = 0; ch < 8; ch++)
                    if (NRF_WDT->RREN & (1UL << ch))
                        NRF_WDT->RR[ch] = WDT_RR_RR_Reload;
            sd_power_mode_set(NRF_POWER_MODE_LOWPWR);
            // While cold charging the charger's watchdog must be fed: check more often
            delay(coldActive ? BQ25798_COLD_CHECK_INTERVAL_MS : BQ25798_SUN_CHECK_INTERVAL_MS);
        }
    }
#endif

    /// Fill free power-metric channels: panel input, battery, system rail (see BQ25798Telemetry.h)
    bool getPowerMetrics(meshtastic_PowerMetrics &pm)
    {
        refresh();
        if (!present || !haveReading)
            return false;

        struct Channel {
            bool *hasV;
            float *v;
            bool *hasI;
            float *i;
        };
        Channel ch[] = {
            {&pm.has_ch1_voltage, &pm.ch1_voltage, &pm.has_ch1_current, &pm.ch1_current},
            {&pm.has_ch2_voltage, &pm.ch2_voltage, &pm.has_ch2_current, &pm.ch2_current},
            {&pm.has_ch3_voltage, &pm.ch3_voltage, &pm.has_ch3_current, &pm.ch3_current},
            {&pm.has_ch4_voltage, &pm.ch4_voltage, &pm.has_ch4_current, &pm.ch4_current},
            {&pm.has_ch5_voltage, &pm.ch5_voltage, &pm.has_ch5_current, &pm.ch5_current},
            {&pm.has_ch6_voltage, &pm.ch6_voltage, &pm.has_ch6_current, &pm.ch6_current},
            {&pm.has_ch7_voltage, &pm.ch7_voltage, &pm.has_ch7_current, &pm.ch7_current},
            {&pm.has_ch8_voltage, &pm.ch8_voltage, &pm.has_ch8_current, &pm.ch8_current},
        };
        const int numCh = sizeof(ch) / sizeof(ch[0]);

        struct Reading {
            const char *name;
            float volts;
            float milliamps;
            bool hasCurrent;
        };
        const Reading readings[] = {
            {"solar input", meas.vbusMv / 1000.0f, (float)meas.ibusMa, true},
            {"battery", meas.vbatMv / 1000.0f, (float)meas.ibatMa, true},
            {"system", meas.vsysMv / 1000.0f, 0.0f, false},
        };

        int next = 0;
        int used[3] = {-1, -1, -1};
        for (int r = 0; r < 3; r++) {
            while (next < numCh && (*ch[next].hasV || *ch[next].hasI))
                next++; // channel already taken by another power sensor (e.g. an INA219)
            if (next >= numCh)
                break;
            *ch[next].hasV = true;
            *ch[next].v = readings[r].volts;
            if (readings[r].hasCurrent) {
                *ch[next].hasI = true;
                *ch[next].i = readings[r].milliamps;
            }
            used[r] = next++;
        }

        if (!loggedChannels) {
            loggedChannels = true;
            LOG_INFO("BQ25798 power telemetry: %s=ch%d, %s=ch%d, %s=ch%d", readings[0].name, used[0] + 1, readings[1].name,
                     used[1] + 1, readings[2].name, used[2] + 1);
        }
        return used[0] >= 0;
    }

  private:
    BQ25798WireBus bus;
    bq25798::Charger charger;
    bq25798::Status status;
    bq25798::Measurements meas;
    bool present = false;
    bool haveReading = false;
    uint8_t errorCount = 0;
    uint32_t lastPollMs = 0;
    uint32_t lastLogMs = 0;
    bool loggedChannels = false;
    bool mpptAnnounced = false; // logged "MPPT re-enabled" since the panel came back
    uint8_t recoveredChecks = 0;
    uint8_t cells = 1;
    bool coldActive = false; // cold charging (BQ25798Cold.h): TS ignored, low current, watchdog on
    bool tempValid = false;  // boardTempC is from a valid TS reading
    float boardTempC = 0;

    /// Build-flag defaults, the values changed by command (saved in flash), and the result
    static bq25798::Settings buildDefaults()
    {
        bq25798::Settings s;
        s.chargeVoltageMv = BQ25798_CHARGE_VOLTAGE_MV;
        s.chargeCurrentMa = BQ25798_CHARGE_CURRENT_MA;
        s.inputCurrentMa = BQ25798_INPUT_CURRENT_MA;
        s.minSystemMv = BQ25798_MIN_SYS_MV;
        s.mppt = BQ25798_ENABLE_MPPT;
        // cold charging defaults come from the Settings member initialisers (build flags)
        return s;
    }
    const bq25798::Settings defaults = buildDefaults();
    bq25798::Overrides overrides;
    bq25798::Settings active = defaults;

    CallbackObserver<BQ25798BatteryLevel, void *> deepSleepObserver =
        CallbackObserver<BQ25798BatteryLevel, void *>(this, &BQ25798BatteryLevel::onDeepSleep);

    bool applyConfig()
    {
        active = bq25798::effectiveSettings(defaults, overrides);
        bq25798::Config cfg;
        cfg.chargeVoltageMv = active.chargeVoltageMv;
        cfg.chargeCurrentMa = active.chargeCurrentMa;
        cfg.inputCurrentMa = active.inputCurrentMa;
        cfg.inputVoltageMv = BQ25798_INPUT_VOLTAGE_MV;
        cfg.minSystemMv = active.minSystemMv;
        cfg.enableMppt = active.mppt;
        cfg.ignoreTs = BQ25798_IGNORE_TS;
        cfg.watchdog = bq25798::kWatchdogOff;
        cfg.tsCool = active.tsCool;
        cfg.tsWarm = active.tsWarm;
        cfg.jeitaIsetC = active.jeitaIsetC;
        cfg.jeitaIsetH = active.jeitaIsetH;
        cfg.jeitaVset = active.jeitaVset;
        if (coldActive) {
            cfg.chargeVoltageMv = (uint16_t)coldVoltageMv();
            cfg.chargeCurrentMa = active.coldChargeMa;
            cfg.ignoreTs = true;
            cfg.watchdog = bq25798::kWatchdog160s;
        }
        if (!charger.configure(cfg)) {
            LOG_ERROR("BQ25798 configuration failed (bus error or unsafe charge voltage)");
            return false;
        }
        return true;
    }

    /// Settings changed by command in an earlier session. A bad or foreign file is ignored and
    /// removed, so the node always comes up with the firmware defaults rather than garbage.
    void loadOverrides()
    {
        uint8_t rec[bq25798::kSettingsRecordSize + 1];
        const size_t n = bq25798StorageLoad(rec, sizeof(rec));
        if (n == 0)
            return;
        if (!bq25798::decodeOverrides(rec, n, cells, overrides)) {
            LOG_WARN("BQ25798: saved settings are invalid, using the firmware defaults");
            bq25798StorageRemove();
            return;
        }
        LOG_INFO("BQ25798: using settings saved by command (mask 0x%04x)", overrides.mask);
    }

    bool saveOverrides()
    {
        uint8_t rec[bq25798::kSettingsRecordSize];
        bq25798::encodeOverrides(overrides, rec);
        return bq25798StorageSave(rec, sizeof(rec));
    }

    /// Apply new overrides to the chip. Returns nullptr on success, or why it was refused (then
    /// the previous settings stay in force).
    const char *changeSettings(const bq25798::Overrides &next)
    {
        const bq25798::Settings now = bq25798::effectiveSettings(defaults, overrides);
        const bq25798::Settings want = bq25798::effectiveSettings(defaults, next);

        // VSYSMIN must stay below VREG (datasheet). 0 = PROG default: 4.2 V / 3.5 V per cell.
        const uint32_t vreg = want.chargeVoltageMv ? want.chargeVoltageMv : 4200u * cells;
        const uint32_t vsys = want.minSystemMv ? want.minSystemMv : 3500u * cells;
        if (vsys >= vreg)
            return "vsysmin must be below vreg";

        // configure() treats 0 as "leave alone", so going back to a hardware default needs a
        // register reset first (REG_RST restores the PROG pin values).
        const bool backToHardware = (now.chargeVoltageMv && !want.chargeVoltageMv) ||
                                    (now.chargeCurrentMa && !want.chargeCurrentMa) ||
                                    (now.inputCurrentMa && !want.inputCurrentMa) || (now.minSystemMv && !want.minSystemMv);

        const bq25798::Overrides previous = overrides;
        overrides = next;
        if ((backToHardware && !charger.resetRegisters()) || !applyConfig()) {
            overrides = previous;
            charger.resetRegisters();
            applyConfig();
            return "the charger did not accept it, kept the previous settings";
        }
        return nullptr;
    }

    uint8_t expectedWatchdog() const { return coldActive ? bq25798::kWatchdog160s : bq25798::kWatchdogOff; }

    /// Normal charge voltage (0 = PROG default, 4.2 V per cell) and the lower one used while cold
    uint32_t normalVoltageMv() const { return active.chargeVoltageMv ? active.chargeVoltageMv : 4200u * cells; }
    uint32_t coldVoltageMv() const
    {
        const uint32_t cold = (uint32_t)active.coldChargeMvPerCell * cells;
        return cold < normalVoltageMv() ? cold : normalVoltageMv();
    }

    static int roundC(float c) { return (int)(c < 0 ? c - 0.5f : c + 0.5f); }

    /// Decide cold charging from the latest readings and switch if needed. `measured` = meas is
    /// from this poll; without a fresh TS reading cold charging stops (fail safe).
    void updateColdMode(bool measured)
    {
        tempValid = measured && bq25798::tsPercentToCelsius(meas.tsPercent, boardTempC);
        bq25798::ColdInputs in;
        in.enabled = active.coldCharge;
        in.inputPresent = status.vbusPresent;
        in.tempValid = tempValid;
        in.tempC = boardTempC;
        in.coldMinC = active.coldMinC;
        const bool want = bq25798::nextColdActive(coldActive, in);
        if (want == coldActive)
            return;
        const char *why = !in.enabled ? "disabled" : !in.inputPresent ? "no input power" : !tempValid ? "temperature unknown"
                                                                       : boardTempC < 0          ? "below coldmin"
                                                                                                 : "warm enough";
        setColdMode(want, why);
    }

    void setColdMode(bool on, const char *why)
    {
        coldActive = on;
        // Leaving cold mode with a charge voltage/current at the PROG default (0 = leave alone):
        // REG_RST brings those back, and TS protection with them, in one step.
        const bool needReset = !on && (!active.chargeVoltageMv || !active.chargeCurrentMa);
        if ((needReset && !charger.resetRegisters()) || !applyConfig()) {
            LOG_ERROR("BQ25798: could not switch cold charging %s", on ? "on" : "off");
            coldActive = false; // stop feeding the watchdog: the chip falls back to its own limits
            charger.resetRegisters();
            applyConfig();
            return;
        }
        if (on)
            LOG_INFO("BQ25798: cold charging on (board %dC): %umA to %umV, TS ignored, charger watchdog on",
                     roundC(boardTempC), (unsigned)active.coldChargeMa, (unsigned)coldVoltageMv());
        else
            LOG_INFO("BQ25798: cold charging off (%s), normal temperature limits", why);
    }

    /// "cold charging" / "too cold, not charging" / "cool, 20% current" / "normal" ...
    void formatBand(char *out, size_t len)
    {
        if (coldActive) {
            snprintf(out, len, "cold charging %umA", (unsigned)active.coldChargeMa);
        } else if (status.tsFlags & 0x08) {
            snprintf(out, len, "too cold, not charging");
        } else if (status.tsFlags & 0x01) {
            snprintf(out, len, "too hot, not charging");
        } else if (status.tsFlags & 0x04) {
            const int pct = bq25798::jeitaPercent(active.jeitaIsetC);
            if (pct)
                snprintf(out, len, "cool, %d%% current", pct);
            else
                snprintf(out, len, "cool, not charging");
        } else if (status.tsFlags & 0x02) {
            const int pct = bq25798::jeitaPercent(active.jeitaIsetH);
            const int drop = bq25798::jeitaVoltageDropMv(active.jeitaVset);
            if (!pct || drop < 0)
                snprintf(out, len, "warm, not charging");
            else
                snprintf(out, len, "warm, %d%% current, vreg -%dmV", pct, drop);
        } else {
            snprintf(out, len, "normal");
        }
    }

    /// "cold on min -10C 100mA 4000mV/cell | cool<10C 20% warm>45C 100% -400mV"; * = changed by command
    void formatTempSettings(char *out, size_t len)
    {
        const uint16_t m = overrides.mask;
        auto star = [&](uint16_t bit) { return (m & bit) ? "*" : ""; };
        char warmV[16]; // "-%dmV" for any int: up to 15 bytes with the terminator (GCC 13+ -Wformat-truncation)
        const int drop = bq25798::jeitaVoltageDropMv(active.jeitaVset);
        if (drop < 0)
            snprintf(warmV, sizeof(warmV), "off");
        else
            snprintf(warmV, sizeof(warmV), "-%dmV", drop);
        snprintf(out, len, "cold %s%s min %dC%s %umA%s %umV/cell%s | cool<%dC%s %d%%%s warm>%dC%s %d%%%s %s%s",
                 active.coldCharge ? "on" : "off", star(bq25798::field::kColdCharge), (int)active.coldMinC,
                 star(bq25798::field::kColdMin), (unsigned)active.coldChargeMa, star(bq25798::field::kColdCurrent),
                 (unsigned)active.coldChargeMvPerCell, star(bq25798::field::kColdVoltage), bq25798::tsCoolC(active.tsCool),
                 star(bq25798::field::kTsCool), bq25798::jeitaPercent(active.jeitaIsetC), star(bq25798::field::kJeitaCool),
                 bq25798::tsWarmC(active.tsWarm), star(bq25798::field::kTsWarm), bq25798::jeitaPercent(active.jeitaIsetH),
                 star(bq25798::field::kJeitaWarmCurrent), warmV, star(bq25798::field::kJeitaWarmVoltage));
    }

    /// "ichg 1500mA* vreg 4200mV ..." from the chip's registers; * = changed by command
    void formatConfigLine(char *out, size_t len)
    {
        bq25798::Config c;
        if (!charger.readConfig(c)) {
            snprintf(out, len, "settings: charger not responding");
            return;
        }
        const uint16_t m = overrides.mask;
        auto star = [&](uint16_t bit) { return (m & bit) ? "*" : ""; };
        snprintf(out, len, "ichg %umA%s vreg %umV%s iin %umA%s vsysmin %umV%s mppt %s%s%s", c.chargeCurrentMa,
                 star(bq25798::field::kChargeCurrent), c.chargeVoltageMv, star(bq25798::field::kChargeVoltage),
                 c.inputCurrentMa, star(bq25798::field::kInputCurrent), c.minSystemMv, star(bq25798::field::kMinSystem),
                 active.mppt ? "on" : "off", star(bq25798::field::kMppt), (active.mppt && !c.enableMppt) ? " (idle)" : "");
    }

    void refresh(bool force = false)
    {
        if (!present)
            return;
        const uint32_t now = millis();
        if (!force && lastPollMs && (now - lastPollMs) < BQ25798_POLL_INTERVAL_MS)
            return;
        lastPollMs = now;

        bool reset = false;
        if (!charger.wasReset(expectedWatchdog(), reset) || !charger.readStatus(status)) {
            // Keep the last good values; give up only after repeated failures
            if (++errorCount >= 5 && haveReading) {
                LOG_WARN("BQ25798 stopped responding");
                haveReading = false;
            }
            return;
        }
        errorCount = 0;

        if (reset) {
            if (status.watchdogExpired)
                LOG_WARN("BQ25798: charger watchdog ran out (missed polls while cold charging), re-applying");
            else
                LOG_WARN("BQ25798 lost its configuration (chip reset), re-applying");
            applyConfig();
        }

        // EN_MPPT clears every night when the panel voltage drops; turn it back on
        bool mpptTurnedOn = false;
        if (!status.vbusPresent)
            mpptAnnounced = false;
        else if (active.mppt && charger.keepMpptOn(status, mpptTurnedOn) && mpptTurnedOn && !mpptAnnounced) {
            mpptAnnounced = true;
            LOG_INFO("BQ25798: panel back, MPPT re-enabled");
        }

        // Read the result of the previous one-shot conversion, then start the next one,
        // so polling never blocks waiting for the ADC.
        const bool measured = charger.readMeasurements(meas);
        if (measured && meas.vbatMv > 0)
            haveReading = true;
        charger.startAdcConversion();

        // Cold charging on/off, and keep the charger's watchdog fed while it is on
        updateColdMode(measured);
        if (coldActive)
            charger.feedWatchdog();

        if (!lastLogMs || (now - lastLogMs) >= BQ25798_LOG_INTERVAL_MS) {
            lastLogMs = now;
            LOG_INFO("BQ25798: bat %umV %dmA | in %umV %dmA%s | sys %umV | %s | die %dC%s", meas.vbatMv, meas.ibatMa,
                     meas.vbusMv, meas.ibusMa, status.powerGood ? "" : " (not good)", meas.vsysMv,
                     bq25798::chargeStateName(status.chargeState), (int)meas.dieTempC,
                     (status.fault0 || status.fault1) ? " FAULT" : "");
            if (status.tsFlags)
                LOG_WARN("BQ25798: battery temperature outside the normal range (TS flags 0x%x, board %dC), charging limited",
                         status.tsFlags, tempValid ? roundC(boardTempC) : -99);
            if (coldActive)
                LOG_INFO("BQ25798: cold charging, board %dC", roundC(boardTempC));
            if (status.fault0 || status.fault1)
                LOG_WARN("BQ25798: fault registers 0x%02x 0x%02x", status.fault0, status.fault1);
        }
    }

    int onDeepSleep(void *)
    {
        // Nothing will feed the charger's watchdog any more: hand temperature control back now
        if (present && coldActive)
            setColdMode(false, "shutting down");
#if BQ25798_SHIP_MODE_ON_LOW_BATTERY
        // Only for a low-battery shutdown, not when the user turns the node off: cut power
        // completely; the charger restores it (and the XIAO cold-boots) once the panel
        // delivers power again. The 10 s delay lets doDeepSleep() finish saving state.
        if (present && power && power->isLowBattery()) {
            LOG_WARN("BQ25798: low battery, entering ship mode; node restarts when solar power returns");
            charger.enterShipMode();
        }
#endif
        return 0;
    }
};

static BQ25798BatteryLevel bq25798Level;

#if BQ25798_WAIT_FOR_SUN_ON_LOW_BATTERY && defined(ARCH_NRF52)
/// Strong definition of the weak hook in src/platform/nrf52/main-nrf52.cpp. cpuDeepSleep() calls
/// it just before System OFF. Only a low-battery shutdown with the charger present is taken over;
/// turning the node off from the app still powers it off normally.
void variant_shutdown()
{
    if (bq25798Level.isPresent() && power && power->isLowBattery()) {
        LOG_WARN("BQ25798: low battery, sleeping until the battery reaches %u mV", (unsigned)BQ25798_RESUME_MV);
        bq25798Level.waitForSun();
    }
}
#endif

/// Polls the charger at least every BQ25798_OWN_POLL_INTERVAL_MS (see periodicPoll())
class BQ25798Poller : public concurrency::OSThread
{
  public:
    BQ25798Poller() : OSThread("BQ25798") {}

  protected:
    int32_t runOnce() override { return bq25798Level.periodicPoll(); }
};

/// Called from Power::setup(); claims the battery-level role if the charger is present.
static bool bq25798Init()
{
    if (!bq25798Level.init())
        return false;
    batteryLevel = &bq25798Level;
    static BQ25798Poller *poller = nullptr;
    if (!poller)
        poller = new BQ25798Poller();
    return true;
}

bool bq25798HasTelemetry()
{
    return bq25798Level.isPresent();
}

bool bq25798GetPowerMetrics(meshtastic_Telemetry *m)
{
    return m && bq25798Level.getPowerMetrics(m->variant.power_metrics);
}

bool bq25798HandleCommand(const char *text, char *reply, size_t replyLen)
{
    return bq25798Level.handleCommand(text, reply, replyLen);
}

#else
static bool bq25798Init()
{
    return false;
}
bool bq25798HasTelemetry()
{
    return false;
}
bool bq25798GetPowerMetrics(meshtastic_Telemetry *)
{
    return false;
}
bool bq25798HandleCommand(const char *, char *, size_t)
{
    return false;
}
#endif
