/**
 * Host unit tests for the BQ25798 overlay: runs the real driver and the real Meshtastic
 * adapter code against a simulated chip. No hardware needed.
 *
 *   g++ -std=c++17 -Wall -Wextra -Werror -I tests/stubs -I overlay/src tests/test_bq25798.cpp -o test_bq25798
 *   ./test_bq25798
 *
 * CI also builds it with the board's real variant.h force-included (-include variant.h),
 * so a macro in the board headers that clashes with a driver name fails here, fast.
 */
#include <cmath>
#include <cstring>

#include "Arduino.h"
#include "Wire.h"

// ---------------------------------------------------------------------------------------
// Recreate the bits of src/Power.cpp that the adapter header expects to find around it
// ---------------------------------------------------------------------------------------
class HasBatteryLevel
{
  public:
    virtual ~HasBatteryLevel() = default;
    virtual int getBatteryPercent() { return -1; }
    virtual uint16_t getBattVoltage() { return 0; }
    virtual bool isBatteryConnect() { return false; }
    virtual bool isVbusIn() { return false; }
    virtual bool isCharging() { return false; }
};
static HasBatteryLevel *batteryLevel;

class Power
{
  public:
    bool lowBattery = false;
    bool isLowBattery() { return lowBattery; }
};
Power fakePower;
Power *power = &fakePower;

uint32_t fakeMillis = 1000;
std::vector<std::string> logLines;
TwoWire Wire;
#include "sleep.h"
Observable<void *> notifyDeepSleep;
#include "FSCommon.h"
#include "SPILock.h"
FakeFs fakeFs;
FakeFsApi fakeFsApi;
concurrency::Lock fakeSpiLock;
concurrency::Lock *spiLock = &fakeSpiLock;

#ifndef SEEED_XIAO_NRF_KIT_I2C
#define SEEED_XIAO_NRF_KIT_I2C // as in the real env: driver enabled by default
#endif
#include "power/BQ25798BatteryLevel.h"

// ---------------------------------------------------------------------------------------
// Simulated chip
// ---------------------------------------------------------------------------------------
struct FakeBQ25798 : TwoWire::Device {
    uint8_t regs[256];
    bool online = true;
    std::vector<std::pair<uint8_t, uint8_t>> writes;

    FakeBQ25798() { powerOnReset(); }
    void powerOnReset()
    {
        memset(regs, 0, sizeof(regs));
        regs[0x00] = 0x04;                   // VSYSMIN 3.5 V
        set16(0x01, 420);                    // VREG 4.20 V
        set16(0x03, 100);                    // ICHG 1 A
        regs[0x05] = 36;                     // VINDPM 3.6 V
        set16(0x06, 300);                    // IINDPM 3 A
        regs[0x0A] = 0x23;                   // CELL = 1S
        regs[0x0F] = 0xA2;                   // EN_CHG set
        regs[0x10] = 0x85;                   // WATCHDOG = 40 s (default)
        regs[0x11] = 0x78;                   // SDRV_CTRL idle
        regs[0x14] = 0x16;                   // EN_IBAT off
        regs[0x15] = 0xAA;                   // MPPT off
        regs[0x17] = 0x7A;                   // JEITA: VREG-400mV warm, 100 % warm, 20 % cool
        regs[0x18] = 0x54;                   // TS_COOL 10 C, TS_WARM 45 C, TS_IGNORE off
        regs[0x1B] |= 0x20;                  // WD_STAT: starts in default mode, watchdog expired
        regs[0x2E] = 0x30;
        regs[0x48] = 0x19;                   // PN = 3 (BQ25798), rev 1
    }
    /// The I2C watchdog ran out: settings back to defaults, except the WATCHDOG field (not reset by
    /// WATCHDOG, datasheet REG0x10); readings and status stay, WD_STAT is set.
    void watchdogExpires()
    {
        const uint8_t ctrl1 = regs[0x10];
        uint8_t adc[0x43 - 0x31];
        memcpy(adc, regs + 0x31, sizeof(adc));
        uint8_t st[7];
        memcpy(st, regs + 0x1B, sizeof(st));
        powerOnReset();
        memcpy(regs + 0x31, adc, sizeof(adc));
        memcpy(regs + 0x1B, st, sizeof(st));
        regs[0x10] = ctrl1 & ~0x08;
        regs[0x1B] |= 0x20;
    }
    void set16(uint8_t r, uint16_t v)
    {
        regs[r] = v >> 8;
        regs[r + 1] = v & 0xFF;
    }
    uint16_t get16(uint8_t r) const { return (uint16_t)((regs[r] << 8) | regs[r + 1]); }
    bool ack() override { return online; }
    uint8_t readReg(uint8_t r) override { return regs[r]; }
    void writeReg(uint8_t r, uint8_t v) override
    {
        writes.push_back({r, v});
        regs[r] = v;
        regs[0x1B] &= ~0x20; // any write puts the chip in host mode (WD_STAT clears)
        if (r == 0x10)
            regs[0x10] &= ~0x08; // WD_RST goes back to 0 by itself
        if (r == 0x09 && (v & 0x40)) {
            const bool wasOnline = online;
            uint8_t adc[0x43 - 0x31];
            memcpy(adc, regs + 0x31, sizeof(adc));
            uint8_t st[7];
            memcpy(st, regs + 0x1B, sizeof(st));
            powerOnReset(); // REG_RST: registers back to defaults (readings and status stay)
            memcpy(regs + 0x31, adc, sizeof(adc));
            memcpy(regs + 0x1B, st, sizeof(st));
            online = wasOnline;
        }
    }
};

/// bq25798::Bus straight onto the fake, for driver-level tests
struct DirectBus : bq25798::Bus {
    FakeBQ25798 &chip;
    explicit DirectBus(FakeBQ25798 &c) : chip(c) {}
    bool readRegs(uint8_t addr, uint8_t r, uint8_t *buf, size_t len) override
    {
        if (!chip.online || addr != 0x6B)
            return false;
        for (size_t i = 0; i < len; i++)
            buf[i] = chip.readReg((uint8_t)(r + i));
        return true;
    }
    bool writeRegs(uint8_t addr, uint8_t r, const uint8_t *buf, size_t len) override
    {
        if (!chip.online || addr != 0x6B)
            return false;
        for (size_t i = 0; i < len; i++)
            chip.writeReg((uint8_t)(r + i), buf[i]);
        return true;
    }
};

// ---------------------------------------------------------------------------------------
static int failures = 0, checks = 0;
#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        checks++;                                                                                                      \
        if (!(cond)) {                                                                                                 \
            failures++;                                                                                                \
            printf("  FAIL  %s:%d  %s\n", __FILE__, __LINE__, #cond);                                                  \
        }                                                                                                              \
    } while (0)
#define CHECK_EQ(a, b)                                                                                                 \
    do {                                                                                                               \
        checks++;                                                                                                      \
        long _a = (long)(a), _b = (long)(b);                                                                           \
        if (_a != _b) {                                                                                                \
            failures++;                                                                                                \
            printf("  FAIL  %s:%d  %s == %s  (got %ld / 0x%lx, expected %ld / 0x%lx)\n", __FILE__, __LINE__, #a, #b, _a, \
                   _a, _b, _b);                                                                                        \
        }                                                                                                              \
    } while (0)
#define SECTION(name) printf("- %s\n", name)

static void setAdc(FakeBQ25798 &c, uint16_t vbat, int16_t ibat, uint16_t vbus, int16_t ibus)
{
    c.set16(0x3B, vbat);
    c.set16(0x33, (uint16_t)ibat);
    c.set16(0x35, vbus);
    c.set16(0x31, (uint16_t)ibus);
    c.set16(0x37, vbus); // VAC1
    c.set16(0x3D, vbat + 10);
    c.set16(0x41, 63);   // 31.5 degC
    c.set16(0x3F, 512);  // 50 %
}

// ---------------------------------------------------------------------------------------
static void testDriver()
{
    using namespace bq25798;

    SECTION("probe / part number");
    {
        FakeBQ25798 c;
        DirectBus b(c);
        Charger ch(b);
        uint8_t info = 0;
        CHECK(ch.probe(&info));
        CHECK_EQ(info, 0x19);
        c.regs[0x48] = 0x00; // what a BQ25896 / other 0x6B device could return
        CHECK(!ch.probe());
        c.regs[0x48] = 0x19;
        c.online = false;
        CHECK(!ch.probe());
    }

    SECTION("cell count from PROG");
    {
        FakeBQ25798 c;
        DirectBus b(c);
        Charger ch(b);
        CHECK_EQ(ch.cellCount(), 1);
        c.regs[0x0A] = 0x40 | 0x23;
        CHECK_EQ(ch.cellCount(), 2);
        c.regs[0x0A] = 0xC0 | 0x23;
        CHECK_EQ(ch.cellCount(), 4);
    }

    SECTION("configure with defaults touches only what it must");
    {
        FakeBQ25798 c;
        DirectBus b(c);
        Charger ch(b);
        CHECK(ch.configure(Config{}));
        CHECK_EQ(c.regs[0x10], 0x80);       // watchdog off, other bits kept
        CHECK_EQ(c.regs[0x15], 0xAB);       // EN_MPPT on, VOC settings kept
        CHECK_EQ(c.regs[0x14], 0x36);       // EN_IBAT on
        CHECK_EQ(c.regs[0x30] & 0xC0, 0xC0); // D+/D- ADC off
        CHECK_EQ(c.regs[0x0F] & 0x20, 0x20); // charging enabled
        CHECK_EQ(c.regs[0x18], 0x54);       // TS not ignored
        CHECK_EQ(c.get16(0x01), 420);        // VREG untouched
        CHECK_EQ(c.get16(0x03), 100);        // ICHG untouched
        CHECK_EQ(c.regs[0x00], 0x04);        // VSYSMIN untouched
        for (auto &w : c.writes)
            CHECK(w.first != 0x01 && w.first != 0x02 && w.first != 0x03 && w.first != 0x04);
    }

    SECTION("configure explicit values: register encoding");
    {
        FakeBQ25798 c;
        DirectBus b(c);
        Charger ch(b);
        Config cfg;
        cfg.chargeVoltageMv = 4100;
        cfg.chargeCurrentMa = 500;
        cfg.inputCurrentMa = 1500;
        cfg.inputVoltageMv = 5000;
        cfg.minSystemMv = 3250;
        cfg.enableMppt = false;
        cfg.ignoreTs = true;
        c.regs[0x00] = 0xC4; // reserved upper bits must survive
        CHECK(ch.configure(cfg));
        CHECK_EQ(c.get16(0x01), 410);
        CHECK_EQ(c.get16(0x03), 50);
        CHECK_EQ(c.get16(0x06), 150);
        CHECK_EQ(c.regs[0x05], 50);
        CHECK_EQ(c.regs[0x00], 0xC3);
        CHECK_EQ(c.regs[0x15] & 0x01, 0);
        CHECK_EQ(c.regs[0x18] & 0x01, 1);
    }

    SECTION("out-of-range values are clamped");
    {
        FakeBQ25798 c;
        DirectBus b(c);
        Charger ch(b);
        Config cfg;
        cfg.chargeCurrentMa = 9000;
        cfg.inputCurrentMa = 20;
        CHECK(ch.configure(cfg));
        CHECK_EQ(c.get16(0x03), 500); // 5 A max
        CHECK_EQ(c.get16(0x06), 10);  // 100 mA min
    }

    SECTION("refuses an over-voltage charge setting for the cell count");
    {
        FakeBQ25798 c;
        DirectBus b(c);
        Charger ch(b);
        Config cfg;
        cfg.chargeVoltageMv = 8400; // 2S value on a 1S-configured chip
        CHECK(!ch.configure(cfg));
        CHECK_EQ(c.get16(0x01), 420);
        CHECK(c.writes.empty());
        c.regs[0x0A] = 0x40 | 0x23; // now 2S
        CHECK(ch.configure(cfg));
        CHECK_EQ(c.get16(0x01), 840);
    }

    SECTION("reset detection via watchdog bits");
    {
        FakeBQ25798 c;
        DirectBus b(c);
        Charger ch(b);
        bool reset = false;
        CHECK(ch.wasReset(kWatchdogOff, reset));
        CHECK(reset); // fresh chip = defaults
        CHECK(ch.configure(Config{}));
        CHECK(ch.wasReset(kWatchdogOff, reset));
        CHECK(!reset);
        c.powerOnReset();
        CHECK(ch.wasReset(kWatchdogOff, reset));
        CHECK(reset);

        // Cold charging: watchdog on at 160 s is expected, not a reset; its expiry is one
        Config cold;
        cold.watchdog = kWatchdog160s;
        CHECK(ch.configure(cold));
        CHECK_EQ(c.regs[0x10] & 0x07, 7);
        CHECK(ch.wasReset(kWatchdog160s, reset));
        CHECK(!reset);
        CHECK(ch.wasReset(kWatchdogOff, reset));
        CHECK(reset); // not what we wrote
        c.watchdogExpires();
        CHECK(ch.wasReset(kWatchdog160s, reset));
        CHECK(reset); // WATCHDOG field unchanged, but WD_STAT says it ran out
        Status s;
        CHECK(ch.readStatus(s));
        CHECK(s.watchdogExpired);
        CHECK(ch.configure(cold)); // any write: host mode again
        CHECK(ch.wasReset(kWatchdog160s, reset));
        CHECK(!reset);
        c.writes.clear();
        CHECK(ch.feedWatchdog());
        CHECK_EQ(c.writes.size(), 1);
        CHECK_EQ(c.writes[0].first, 0x10);
        CHECK_EQ(c.writes[0].second & 0x0F, 0x0F); // WD_RST + 160 s
    }

    SECTION("JEITA and TS_IGNORE: encoding, read-back and write order");
    {
        FakeBQ25798 c;
        DirectBus b(c);
        Charger ch(b);
        Config cfg;
        CHECK(ch.configure(cfg));
        CHECK_EQ(c.regs[0x17], 0x7A); // chip defaults written back unchanged
        CHECK_EQ(c.regs[0x18], 0x54);
        cfg.jeitaVset = 0;  // suspend when warm
        cfg.jeitaIsetH = 2; // 40 %
        cfg.jeitaIsetC = 0; // suspend when cool
        cfg.tsCool = 3;     // 20 C
        cfg.tsWarm = 0;     // 40 C
        CHECK(ch.configure(cfg));
        CHECK_EQ(c.regs[0x17], (0 << 5) | (2 << 3) | (0 << 1));
        CHECK_EQ(c.regs[0x18], (3 << 6) | (0 << 4) | 0x04);
        Config back;
        CHECK(ch.readConfig(back));
        CHECK_EQ(back.jeitaVset, 0);
        CHECK_EQ(back.jeitaIsetH, 2);
        CHECK_EQ(back.jeitaIsetC, 0);
        CHECK_EQ(back.tsCool, 3);
        CHECK_EQ(back.tsWarm, 0);
        CHECK(!back.ignoreTs);
        CHECK_EQ(back.watchdog, 0);

        Config bad;
        bad.jeitaIsetC = 4;
        CHECK(!ch.configure(bad));
        bad = Config();
        bad.watchdog = 8;
        CHECK(!ch.configure(bad));

        // Entering cold mode: current/voltage lowered and watchdog on BEFORE TS is ignored
        Config cold;
        cold.chargeCurrentMa = 100;
        cold.chargeVoltageMv = 4000;
        cold.ignoreTs = true;
        cold.watchdog = kWatchdog160s;
        c.writes.clear();
        CHECK(ch.configure(cold));
        CHECK_EQ(c.regs[0x18] & 0x01, 1);
        int ichgAt = -1, wdAt = -1, ignoreAt = -1;
        for (size_t i = 0; i < c.writes.size(); i++) {
            if (c.writes[i].first == 0x04)
                ichgAt = (int)i;
            if (c.writes[i].first == 0x10 && (c.writes[i].second & 0x07) == 7)
                wdAt = (int)i;
            if (c.writes[i].first == 0x18 && (c.writes[i].second & 0x01))
                ignoreAt = (int)i;
        }
        CHECK(ichgAt >= 0 && wdAt >= 0 && ignoreAt > ichgAt && ignoreAt > wdAt);
        CHECK(ch.readConfig(back));
        CHECK(back.ignoreTs);
        CHECK_EQ(back.watchdog, 7);

        // Leaving: TS checked again BEFORE the current goes back up
        Config normal;
        normal.chargeCurrentMa = 1500;
        normal.chargeVoltageMv = 4200;
        c.writes.clear();
        CHECK(ch.configure(normal));
        int tsAt = -1;
        ichgAt = -1;
        for (size_t i = 0; i < c.writes.size(); i++) {
            if (c.writes[i].first == 0x18 && !(c.writes[i].second & 0x01) && tsAt < 0)
                tsAt = (int)i;
            if (c.writes[i].first == 0x04)
                ichgAt = (int)i;
        }
        CHECK(tsAt >= 0 && ichgAt > tsAt);
        CHECK_EQ(c.regs[0x18] & 0x01, 0);
        CHECK_EQ(c.regs[0x10] & 0x07, 0);
    }

    SECTION("ADC readout (big-endian, signed currents, scaling)");
    {
        FakeBQ25798 c;
        DirectBus b(c);
        Charger ch(b);
        setAdc(c, 3912, -120, 18230, 210);
        Measurements m;
        CHECK(ch.readMeasurements(m));
        CHECK_EQ(m.vbatMv, 3912);
        CHECK_EQ(m.ibatMa, -120);
        CHECK_EQ(m.vbusMv, 18230);
        CHECK_EQ(m.ibusMa, 210);
        CHECK_EQ(m.vac1Mv, 18230);
        CHECK_EQ(m.vsysMv, 3922);
        CHECK(std::fabs(m.dieTempC - 31.5f) < 0.01f);
        CHECK(std::fabs(m.tsPercent - 50.0f) < 0.05f);
        c.set16(0x41, (uint16_t)-20); // -10 degC
        CHECK(ch.readMeasurements(m));
        CHECK(std::fabs(m.dieTempC + 10.0f) < 0.01f);
    }

    SECTION("status decoding");
    {
        FakeBQ25798 c;
        DirectBus b(c);
        Charger ch(b);
        c.regs[0x1B] = 0x09;                    // PG + VBUS present
        c.regs[0x1C] = (3 << 5) | (0x0B << 1); // fast charge CC, VBUS_STAT 0xB
        c.regs[0x1D] = 0x01;                    // battery present
        c.regs[0x1F] = 0x08;                    // TS cold
        c.regs[0x20] = 0x40;
        Status s;
        CHECK(ch.readStatus(s));
        CHECK(s.vbusPresent);
        CHECK(s.powerGood);
        CHECK(s.batteryPresent);
        CHECK(s.chargeState == ChargeState::FastCC);
        CHECK_EQ(s.vbusType, 0x0B);
        CHECK_EQ(s.tsFlags, 0x08);
        CHECK_EQ(s.fault0, 0x40);
        CHECK(isChargingState(ChargeState::TaperCV));
        CHECK(!isChargingState(ChargeState::Done));
        CHECK(!isChargingState(ChargeState::NotCharging));
        CHECK(strcmp(chargeStateName(ChargeState::Done), "Charge done") == 0);
    }

    SECTION("ADC one-shot trigger and ship mode");
    {
        FakeBQ25798 c;
        DirectBus b(c);
        Charger ch(b);
        CHECK(ch.startAdcConversion());
        CHECK_EQ(c.regs[0x2E], 0xD0); // ADC_EN | one-shot | 14-bit
        CHECK(ch.enterShipMode());
        CHECK_EQ(c.regs[0x11], 0x7C); // SDRV_CTRL = ship, SDRV_DLY = 10 s, upper bits kept
    }

    SECTION("bus error during configure is reported");
    {
        FakeBQ25798 c;
        DirectBus b(c);
        Charger ch(b);
        c.online = false;
        CHECK(!ch.configure(Config{}));
    }

    SECTION("OCV percent (Meshtastic default Li-ion curve)");
    {
        const uint16_t ocv[11] = {4190, 4050, 3990, 3890, 3800, 3720, 3630, 3530, 3420, 3300, 3100};
        CHECK_EQ(ocvPercent(4250, ocv, 11), 100);
        CHECK_EQ(ocvPercent(4190, ocv, 11), 100);
        CHECK_EQ(ocvPercent(3800, ocv, 11), 60);
        CHECK_EQ(ocvPercent(3850, ocv, 11), 66);
        CHECK_EQ(ocvPercent(3100, ocv, 11), 0);
        CHECK_EQ(ocvPercent(2900, ocv, 11), 0);
        int last = 101;
        for (uint16_t mv = 3000; mv <= 4300; mv += 5) {
            int p = ocvPercent(mv, ocv, 11);
            CHECK(p >= 0 && p <= 100);
            if (last != 101)
                CHECK(p >= last); // monotonic
            last = p;
        }
    }
}

// ---------------------------------------------------------------------------------------
static void testMeshtasticAdapter()
{
    SECTION("adapter: not detected -> falls through to stock behaviour");
    {
        FakeBQ25798 other;
        other.regs[0x48] = 0x00; // some other device at 0x6B
        Wire.dev = &other;
        Wire.devAddr = 0x6B;
        BQ25798BatteryLevel probeOnly;
        CHECK(!probeOnly.init());
        CHECK(other.writes.empty()); // never touches a chip it doesn't recognise
        meshtastic_Telemetry t = {};
        CHECK(!probeOnly.getPowerMetrics(t.variant.power_metrics)); // no telemetry without a chip
        CHECK(!probeOnly.isPresent());
        Wire.dev = nullptr;
        CHECK(!probeOnly.init());
    }

    FakeBQ25798 chip;
    Wire.dev = &chip;
    Wire.devAddr = 0x6B;
    setAdc(chip, 3912, 250, 18230, 90);
    chip.regs[0x1B] = 0x09;
    chip.regs[0x1C] = 3 << 5;
    chip.regs[0x1D] = 0x01;

    SECTION("adapter: init claims the battery-level role and configures the chip");
    batteryLevel = nullptr;
    CHECK(bq25798Init());
    CHECK(batteryLevel == &bq25798Level);
    CHECK_EQ(chip.regs[0x10] & 0x07, 0);
    CHECK_EQ(chip.regs[0x15] & 0x01, 1);
    CHECK_EQ(chip.regs[0x2E], 0xD0);
    CHECK_EQ(chip.get16(0x03), BQ25798_CHARGE_CURRENT_MA ? BQ25798_CHARGE_CURRENT_MA / 10 : 100); // 1.5 A default, 0 = PROG
    CHECK_EQ(notifyDeepSleep.observers.size(), 1);

    SECTION("adapter: readings");
    CHECK_EQ(batteryLevel->getBattVoltage(), 3912);
    CHECK(batteryLevel->isBatteryConnect());
    CHECK(batteryLevel->isVbusIn());
    CHECK(batteryLevel->isCharging());
    CHECK_EQ(batteryLevel->getBatteryPercent(), 72);
    bool logged = false;
    for (auto &l : logLines)
        logged |= l.find("BQ25798: bat 3912mV 250mA | in 18230mV 90mA | sys 3922mV | Fast charge (CC)") != std::string::npos;
    CHECK(logged);

    SECTION("adapter: power telemetry channels (no other power sensor)");
    CHECK(bq25798HasTelemetry());
    CHECK(!bq25798GetPowerMetrics(nullptr));
    {
        meshtastic_Telemetry t = {};
        logLines.clear();
        CHECK(bq25798GetPowerMetrics(&t));
        const auto &pm = t.variant.power_metrics;
        CHECK(pm.has_ch1_voltage && pm.has_ch1_current); // solar input
        CHECK(std::fabs(pm.ch1_voltage - 18.23f) < 0.001f);
        CHECK(std::fabs(pm.ch1_current - 90.0f) < 0.001f);
        CHECK(pm.has_ch2_voltage && pm.has_ch2_current); // battery
        CHECK(std::fabs(pm.ch2_voltage - 3.912f) < 0.001f);
        CHECK(std::fabs(pm.ch2_current - 250.0f) < 0.001f);
        CHECK(pm.has_ch3_voltage && !pm.has_ch3_current); // system rail: voltage only
        CHECK(std::fabs(pm.ch3_voltage - 3.922f) < 0.001f);
        CHECK(!pm.has_ch4_voltage && !pm.has_ch4_current);
        bool mapped = false;
        for (auto &l : logLines)
            mapped |= l.find("solar input=ch1, battery=ch2, system=ch3") != std::string::npos;
        CHECK(mapped);
    }

    SECTION("adapter: power telemetry never overwrites another sensor's channel");
    {
        meshtastic_Telemetry t = {};
        auto &pm = t.variant.power_metrics;
        pm.has_ch1_voltage = true; // e.g. an INA219 already reported on ch1
        pm.ch1_voltage = 12.5f;
        pm.has_ch3_current = true; // and something put a current on ch3
        pm.ch3_current = 7.0f;
        CHECK(bq25798GetPowerMetrics(&t));
        CHECK(std::fabs(pm.ch1_voltage - 12.5f) < 0.001f && !pm.has_ch1_current);
        CHECK(std::fabs(pm.ch2_voltage - 18.23f) < 0.001f); // solar moved to ch2
        CHECK(std::fabs(pm.ch3_current - 7.0f) < 0.001f && !pm.has_ch3_voltage);
        CHECK(std::fabs(pm.ch4_voltage - 3.912f) < 0.001f); // battery skipped ch3
        CHECK(std::fabs(pm.ch5_voltage - 3.922f) < 0.001f);
    }
    {
        meshtastic_Telemetry t = {};
        auto &pm = t.variant.power_metrics;
        bool *has[] = {&pm.has_ch1_voltage, &pm.has_ch2_voltage, &pm.has_ch3_voltage, &pm.has_ch4_voltage,
                       &pm.has_ch5_voltage, &pm.has_ch6_voltage, &pm.has_ch7_voltage, &pm.has_ch8_voltage};
        for (auto *h : has)
            *h = true;
        CHECK(!bq25798GetPowerMetrics(&t)); // all channels taken: nothing added
        CHECK(!pm.has_ch1_current && pm.ch1_voltage == 0.0f);
    }

    SECTION("adapter: polling is throttled");
    setAdc(chip, 3700, -40, 0, 0);
    chip.regs[0x1B] = 0x00;
    chip.regs[0x1C] = 0;
    fakeMillis += 1000;
    CHECK_EQ(batteryLevel->getBattVoltage(), 3912); // cached
    fakeMillis += BQ25798_POLL_INTERVAL_MS;
    CHECK_EQ(batteryLevel->getBattVoltage(), 3700);
    CHECK(!batteryLevel->isVbusIn());
    CHECK(!batteryLevel->isCharging());

    SECTION("adapter: input present but not power-good is not external power");
    chip.regs[0x1B] = 0x01;
    fakeMillis += BQ25798_POLL_INTERVAL_MS;
    CHECK(!batteryLevel->isVbusIn());
    chip.regs[0x1B] = 0x00;

    SECTION("adapter: charge done reports 100 %");
    chip.regs[0x1C] = 7 << 5;
    fakeMillis += BQ25798_POLL_INTERVAL_MS;
    CHECK_EQ(batteryLevel->getBatteryPercent(), 100);
    chip.regs[0x1C] = 0;
    fakeMillis += BQ25798_POLL_INTERVAL_MS;

    SECTION("adapter: I2C glitches never produce a 0 mV battery");
    chip.online = false;
    for (int i = 0; i < 8; i++) {
        fakeMillis += BQ25798_POLL_INTERVAL_MS;
        uint16_t mv = batteryLevel->getBattVoltage();
        bool connected = batteryLevel->isBatteryConnect();
        CHECK(!(connected && mv == 0));
        if (i < 3) {
            CHECK(connected);
            CHECK_EQ(mv, 3700); // last good value kept through short glitches
        }
    }
    CHECK(!batteryLevel->isBatteryConnect()); // gave up after repeated failures
    chip.online = true;
    fakeMillis += BQ25798_POLL_INTERVAL_MS;
    CHECK(batteryLevel->isBatteryConnect());
    CHECK_EQ(batteryLevel->getBattVoltage(), 3700);

    SECTION("adapter: re-applies config after a chip reset");
    chip.powerOnReset();
    setAdc(chip, 3690, -40, 0, 0);
    chip.regs[0x1D] = 0x01;
    logLines.clear();
    fakeMillis += BQ25798_POLL_INTERVAL_MS;
    batteryLevel->getBattVoltage();
    CHECK_EQ(chip.regs[0x10] & 0x07, 0);
    CHECK_EQ(chip.regs[0x15] & 0x01, 1);
    bool warned = false;
    for (auto &l : logLines)
        warned |= l.find("re-applying") != std::string::npos;
    CHECK(warned);

    SECTION("adapter: MPPT is turned back on when the panel returns");
    {
        auto poll = [&]() {
            fakeMillis += BQ25798_POLL_INTERVAL_MS;
            batteryLevel->getBattVoltage();
        };
        auto mpptWrites = [&]() {
            int n = 0;
            for (auto &w : chip.writes)
                n += w.first == 0x15;
            return n;
        };
        auto mpptLogs = [&]() {
            int n = 0;
            for (auto &l : logLines)
                n += l.find("MPPT re-enabled") != std::string::npos;
            return n;
        };
        chip.regs[0x15] &= ~0x01; // night: the chip cleared EN_MPPT when VBUS dropped
        chip.regs[0x1B] = 0x00;
        chip.regs[0x1E] = 0x00;
        chip.writes.clear();
        poll();
        CHECK_EQ(chip.regs[0x15] & 0x01, 0); // nothing to track in the dark
        CHECK_EQ(mpptWrites(), 0);

        chip.regs[0x1B] = 0x09; // morning: VBUS present + power good
        chip.regs[0x1E] = 0x10; // ...but VBAT < VSYSMIN, the chip would refuse EN_MPPT
        poll();
        CHECK_EQ(chip.regs[0x15] & 0x01, 0);

        chip.regs[0x1E] = 0x00; // battery above VSYSMIN
        logLines.clear();
        poll();
        CHECK_EQ(chip.regs[0x15] & 0x01, 1);
        CHECK_EQ(chip.regs[0x15] & 0xFE, 0xAA & 0xFE); // other MPPT settings untouched
        CHECK_EQ(mpptLogs(), 1);

        chip.writes.clear();
        poll();
        CHECK_EQ(mpptWrites(), 0); // already on: no MPPT writes every poll

        chip.regs[0x15] &= ~0x01; // cleared again while the panel is still there
        poll();
        CHECK_EQ(chip.regs[0x15] & 0x01, 1);
        CHECK_EQ(mpptLogs(), 1); // fixed silently, no log spam

        chip.regs[0x1B] = 0x00; // next night, then next morning: logged again
        chip.regs[0x15] &= ~0x01;
        poll();
        chip.regs[0x1B] = 0x09;
        poll();
        CHECK_EQ(chip.regs[0x15] & 0x01, 1);
        CHECK_EQ(mpptLogs(), 2);
    }

    SECTION("adapter: wait-for-sun only reboots once the battery has recovered");
    {
        chip.regs[0x1B] = 0x00;
        setAdc(chip, 3080, -15, 0, 0); // flat, dark
        CHECK(!bq25798Level.sunCheck());
        CHECK(!bq25798Level.sunCheck());

        chip.regs[0x1B] = 0x09; // sun: charging
        chip.regs[0x15] &= ~0x01;
        setAdc(chip, 3400, 900, 17500, 250);
        CHECK(!bq25798Level.sunCheck());
        CHECK_EQ(chip.regs[0x15] & 0x01, 1); // keeps MPPT on while it waits

        setAdc(chip, BQ25798_RESUME_MV + 50, 900, 17500, 250);
        CHECK(!bq25798Level.sunCheck()); // one good reading is not enough
        setAdc(chip, BQ25798_RESUME_MV - 10, 900, 17500, 250);
        CHECK(!bq25798Level.sunCheck()); // a dip starts the count again
        setAdc(chip, BQ25798_RESUME_MV + 50, 900, 17500, 250);
        CHECK(!bq25798Level.sunCheck());
        CHECK(bq25798Level.sunCheck()); // two in a row: reboot

        chip.online = false;
        CHECK(!bq25798Level.sunCheck()); // bus error: keep waiting, never reboot on garbage
        chip.online = true;

        chip.powerOnReset(); // charger reset while we wait: config comes back
        setAdc(chip, 3300, 100, 6000, 80);
        chip.regs[0x1B] = 0x09;
        chip.regs[0x1D] = 0x01;
        CHECK(!bq25798Level.sunCheck());
        CHECK_EQ(chip.regs[0x10] & 0x07, 0); // watchdog off again
        setAdc(chip, 0, 0, 0, 0);
        CHECK(!bq25798Level.sunCheck()); // a 0 mV reading never counts
    }

    SECTION("adapter: ship mode only on low-battery shutdown, and only if enabled");
    uint8_t before = chip.regs[0x11];
    fakePower.lowBattery = false;
    notifyDeepSleep.notifyObservers(nullptr);
    CHECK_EQ(chip.regs[0x11], before); // user shutdown: leave power alone
    fakePower.lowBattery = true;
    notifyDeepSleep.notifyObservers(nullptr);
#if BQ25798_SHIP_MODE_ON_LOW_BATTERY
    CHECK_EQ(chip.regs[0x11] & 0x07, 0x04);
#else
    CHECK_EQ(chip.regs[0x11], before); // default: no ship FET on the solar carrier, so no ship mode
#endif
}

// ---------------------------------------------------------------------------------------
// Remote settings: "bq ..." text commands and the flash record
// ---------------------------------------------------------------------------------------
static bool has(const char *haystack, const char *needle)
{
    return haystack && strstr(haystack, needle) != nullptr;
}

static void testSettingsParser()
{
    using namespace bq25798;
    Settings defaults;
    defaults.chargeCurrentMa = 1500;
    defaults.mppt = true;
    const Overrides none;

    SECTION("settings: which texts are commands");
    CHECK(isCommandText("bq"));
    CHECK(isCommandText("bq status"));
    CHECK(isCommandText("  /BQ ichg 1200"));
    CHECK(isCommandText("Bq\n"));
    CHECK(!isCommandText("bqx"));
    CHECK(!isCommandText("abq"));
    CHECK(!isCommandText("b"));
    CHECK(!isCommandText(""));
    CHECK(!isCommandText(nullptr));
    CHECK(!isCommandText("hello bq"));

    SECTION("settings: help, status, reset");
    CHECK(parseCommand("hello", none, defaults, 1).action == Action::NotCommand);
    CHECK(parseCommand("bq", none, defaults, 1).action == Action::Help);
    CHECK(parseCommand("bq help", none, defaults, 1).action == Action::Help);
    CHECK(parseCommand("bq ?", none, defaults, 1).action == Action::Help);
    CHECK(parseCommand("bq status", none, defaults, 1).action == Action::Status);
    CHECK(parseCommand("BQ STATUS", none, defaults, 1).action == Action::Status);
    CHECK(parseCommand("bq status now", none, defaults, 1).action == Action::Error);
    CHECK(parseCommand("bq reset", none, defaults, 1).action == Action::Reset);
    CHECK(parseCommand("bq version", none, defaults, 1).action == Action::Version);
    CHECK(parseCommand("bq version 2", none, defaults, 1).action == Action::Error);
    CHECK(strlen(kHelpText) < 200);

    SECTION("settings: numbers and units");
    {
        Command c = parseCommand("bq ichg 1200", none, defaults, 1);
        CHECK(c.action == Action::Set);
        CHECK_EQ(c.next.mask, field::kChargeCurrent);
        CHECK_EQ(c.next.values.chargeCurrentMa, 1200);
        CHECK(has(c.message, "ichg 1200mA"));
        CHECK_EQ(parseCommand("bq ichg 1.2a", none, defaults, 1).next.values.chargeCurrentMa, 1200);
        CHECK_EQ(parseCommand("bq ichg 1200mA", none, defaults, 1).next.values.chargeCurrentMa, 1200);
        CHECK_EQ(parseCommand("bq vreg 4.1v", none, defaults, 1).next.values.chargeVoltageMv, 4100);
        CHECK_EQ(parseCommand("bq vreg 4.15V", none, defaults, 1).next.values.chargeVoltageMv, 4150);
        CHECK_EQ(parseCommand("bq vreg 3600mv", none, defaults, 1).next.values.chargeVoltageMv, 3600);
        CHECK_EQ(parseCommand("bq iin 1000", none, defaults, 1).next.values.inputCurrentMa, 1000);
        CHECK_EQ(parseCommand("bq vsysmin 3300", none, defaults, 1).next.values.minSystemMv, 3300);
        CHECK(parseCommand("bq ichg 1.5", none, defaults, 1).action == Action::Error); // amps or mA? refuse
        CHECK(parseCommand("bq ichg abc", none, defaults, 1).action == Action::Error);
        CHECK(parseCommand("bq ichg 12x", none, defaults, 1).action == Action::Error);
        CHECK(parseCommand("bq ichg 1200mv", none, defaults, 1).action == Action::Error); // wrong unit
        CHECK(parseCommand("bq ichg", none, defaults, 1).action == Action::Error);
        CHECK(parseCommand("bq ichg 1200 now", none, defaults, 1).action == Action::Error);
        CHECK(parseCommand("bq ichg 99999999999", none, defaults, 1).action == Action::Error);
    }

    SECTION("settings: limits");
    {
        Command c = parseCommand("bq ichg 50", none, defaults, 1);
        CHECK(c.action == Action::Error);
        CHECK(has(c.message, "ichg must be 100-2000 mA"));
        CHECK(parseCommand("bq ichg 2001", none, defaults, 1).action == Action::Error);
        CHECK(parseCommand("bq ichg 2000", none, defaults, 1).action == Action::Set);
        CHECK(parseCommand("bq vreg 4201", none, defaults, 1).action == Action::Error); // never above 4.2 V/cell
        CHECK(parseCommand("bq vreg 4.4v", none, defaults, 1).action == Action::Error);
        CHECK(parseCommand("bq vreg 3499", none, defaults, 1).action == Action::Error);
        CHECK(parseCommand("bq vreg 8400", none, defaults, 2).action == Action::Set); // 2S pack
        CHECK(parseCommand("bq vreg 8401", none, defaults, 2).action == Action::Error);
        CHECK(parseCommand("bq iin 1501", none, defaults, 1).action == Action::Error); // above the ILIM resistors
        CHECK(parseCommand("bq iin 99", none, defaults, 1).action == Action::Error);
        CHECK(parseCommand("bq vsysmin 2900", none, defaults, 1).action == Action::Error);
        CHECK(parseCommand("bq vsysmin 3800", none, defaults, 1).action == Action::Error);
    }

    SECTION("settings: mppt, default, unknown");
    {
        Command c = parseCommand("bq mppt off", none, defaults, 1);
        CHECK(c.action == Action::Set);
        CHECK_EQ(c.next.mask, field::kMppt);
        CHECK(!c.next.values.mppt);
        CHECK(parseCommand("bq mppt ON", none, defaults, 1).next.values.mppt);
        CHECK(parseCommand("bq mppt maybe", none, defaults, 1).action == Action::Error);
        CHECK(parseCommand("bq mppt", none, defaults, 1).action == Action::Error);

        Overrides cur;
        cur.mask = field::kChargeCurrent | field::kMppt;
        cur.values.chargeCurrentMa = 1200;
        cur.values.mppt = false;
        c = parseCommand("bq ichg default", cur, defaults, 1);
        CHECK(c.action == Action::Set);
        CHECK_EQ(c.next.mask, field::kMppt); // only ichg went back
        CHECK(has(c.message, "ichg 1500mA (default)"));
        CHECK_EQ(parseCommand("bq mppt default", cur, defaults, 1).next.mask, field::kChargeCurrent);
        CHECK(has(parseCommand("bq vreg default", cur, defaults, 1).message, "hardware default"));

        c = parseCommand("bq foo 12", cur, defaults, 1);
        CHECK(c.action == Action::Error);
        CHECK(has(c.message, "unknown 'foo'"));

        Settings eff = effectiveSettings(defaults, cur);
        CHECK_EQ(eff.chargeCurrentMa, 1200);
        CHECK(!eff.mppt);
        CHECK_EQ(eff.chargeVoltageMv, 0);
    }

    SECTION("settings: flash record");
    {
        Overrides o;
        o.mask = field::kChargeVoltage | field::kChargeCurrent | field::kMppt;
        o.values.chargeVoltageMv = 4100;
        o.values.chargeCurrentMa = 1200;
        o.values.mppt = false;
        uint8_t rec[kSettingsRecordSize];
        encodeOverrides(o, rec);
        Overrides back;
        CHECK(decodeOverrides(rec, sizeof(rec), 1, back));
        CHECK_EQ(back.mask, o.mask);
        CHECK_EQ(back.values.chargeVoltageMv, 4100);
        CHECK_EQ(back.values.chargeCurrentMa, 1200);
        CHECK(!back.values.mppt);

        Overrides untouched;
        CHECK(!decodeOverrides(rec, sizeof(rec) - 1, 1, untouched)); // short
        uint8_t bad[kSettingsRecordSize];
        memcpy(bad, rec, sizeof(bad));
        bad[10] ^= 0x01; // flipped bit: checksum catches it
        CHECK(!decodeOverrides(bad, sizeof(bad), 1, untouched));
        memcpy(bad, rec, sizeof(bad));
        bad[0] = 'X'; // not ours
        CHECK(!decodeOverrides(bad, sizeof(bad), 1, untouched));
        CHECK_EQ(untouched.mask, 0);

        Overrides wild = o;
        wild.values.chargeVoltageMv = 4500; // valid record, unsafe value: refused
        encodeOverrides(wild, rec);
        CHECK(!decodeOverrides(rec, sizeof(rec), 1, untouched));
        wild = o;
        wild.mask = 0x8000; // unknown field
        encodeOverrides(wild, rec);
        CHECK(!decodeOverrides(rec, sizeof(rec), 1, untouched));
    }
}

static void testRemoteCommands()
{
    // Build-flag default for the charge current, and what the chip has without one (PROG: 1 A)
    const unsigned defIchg = BQ25798_CHARGE_CURRENT_MA ? BQ25798_CHARGE_CURRENT_MA : 1000;
    char reply[200];
    char expect[128];

    FakeBQ25798 chip;
    Wire.dev = &chip;
    Wire.devAddr = 0x6B;
    setAdc(chip, 3912, 250, 18230, 90);
    chip.regs[0x1B] = 0x09;
    chip.regs[0x1C] = 3 << 5;
    chip.regs[0x1D] = 0x01;
    fakeFs.files.clear();
    fakeMillis += BQ25798_POLL_INTERVAL_MS;

    SECTION("remote: not a command / help");
    CHECK(!bq25798HandleCommand("hello there", reply, sizeof(reply)));
    CHECK(bq25798HandleCommand("bq help", reply, sizeof(reply)));
    CHECK(!strcmp(reply, bq25798::kHelpText));
    CHECK(bq25798HandleCommand("bq version", reply, sizeof(reply)));
    CHECK(!strcmp(reply, "solar build " BQ25798_BUILD_ID));

    SECTION("remote: status shows readings and the settings read back from the chip");
    CHECK(bq25798HandleCommand("bq status", reply, sizeof(reply)));
    CHECK(has(reply, "bat 3912mV +250mA | in 18230mV 90mA | Fast charge (CC) | die 31C"));
    snprintf(expect, sizeof(expect), "ichg %umA vreg 4200mV iin 3000mA vsysmin 3500mV mppt on\n", defIchg);
    CHECK(has((std::string(reply) + "\n").c_str(), expect));
    CHECK(strlen(reply) < 200);

    SECTION("remote: change a setting -> applied at once and saved");
    CHECK(bq25798HandleCommand("bq ichg 1200", reply, sizeof(reply)));
    CHECK(has(reply, "ok: ichg 1200mA, saved"));
    CHECK(has(reply, "ichg 1200mA* vreg 4200mV "));
    CHECK_EQ(chip.get16(0x03), 120);
    CHECK(fakeFs.files.count("/prefs/bq25798.bin"));
    CHECK_EQ(fakeFs.files["/prefs/bq25798.bin"].size(), bq25798::kSettingsRecordSize);

    SECTION("remote: a bad value changes nothing");
    CHECK(bq25798HandleCommand("bq ichg 5000", reply, sizeof(reply)));
    CHECK(has(reply, "error: ichg must be 100-2000 mA"));
    CHECK_EQ(chip.get16(0x03), 120);
    CHECK(bq25798HandleCommand("bq vreg 4.5v", reply, sizeof(reply)));
    CHECK(has(reply, "error:"));
    CHECK_EQ(chip.get16(0x01), 420);

    SECTION("remote: mppt off stays off, also when the panel comes back");
    CHECK(bq25798HandleCommand("bq mppt off", reply, sizeof(reply)));
    CHECK(has(reply, "mppt off*"));
    CHECK_EQ(chip.regs[0x15] & 0x01, 0);
    chip.regs[0x1B] = 0x09;
    chip.regs[0x1E] = 0x00;
    fakeMillis += BQ25798_POLL_INTERVAL_MS;
    bq25798Level.getBattVoltage();
    CHECK_EQ(chip.regs[0x15] & 0x01, 0);
    CHECK(bq25798HandleCommand("bq mppt on", reply, sizeof(reply)));
    CHECK_EQ(chip.regs[0x15] & 0x01, 1);
    chip.regs[0x15] &= ~0x01; // night clears it...
    CHECK(bq25798HandleCommand("bq status", reply, sizeof(reply)));
    CHECK(has(reply, "mppt on* (idle)") || chip.regs[0x15] & 0x01); // ...or the poll already set it again

    SECTION("remote: vreg and vsysmin, and vsysmin must stay below vreg");
    CHECK(bq25798HandleCommand("bq vreg 3600", reply, sizeof(reply)));
    CHECK_EQ(chip.get16(0x01), 360);
    CHECK(bq25798HandleCommand("bq vsysmin 3700", reply, sizeof(reply)));
    CHECK(has(reply, "error: vsysmin must be below vreg"));
    CHECK_EQ(chip.regs[0x00] & 0x3F, 4); // still 3.5 V
    CHECK(bq25798HandleCommand("bq vreg 4100", reply, sizeof(reply)));
    CHECK(bq25798HandleCommand("bq vsysmin 3250", reply, sizeof(reply)));
    CHECK_EQ(chip.regs[0x00] & 0x3F, 3); // 3.25 V
    CHECK(has(reply, "vsysmin 3250mV*"));
    CHECK(bq25798HandleCommand("bq iin 1000", reply, sizeof(reply)));
    CHECK_EQ(chip.get16(0x06), 100);

    SECTION("remote: saved settings come back after a reboot");
    {
        chip.powerOnReset(); // power cycle: chip back at PROG defaults
        setAdc(chip, 3900, 100, 18000, 50);
        chip.regs[0x1D] = 0x01;
        logLines.clear();
        auto *rebooted = new BQ25798BatteryLevel(); // leaked on purpose: the test Observable keeps a pointer
        CHECK(rebooted->init());
        CHECK_EQ(chip.get16(0x03), 120);
        CHECK_EQ(chip.get16(0x01), 410);
        CHECK_EQ(chip.regs[0x00] & 0x3F, 3);
        CHECK_EQ(chip.get16(0x06), 100);
        CHECK_EQ(chip.regs[0x15] & 0x01, 1);
        bool loaded = false;
        for (auto &l : logLines)
            loaded |= l.find("using settings saved by command") != std::string::npos;
        CHECK(loaded);
        CHECK(rebooted->handleCommand("bq status", reply, sizeof(reply)));
        CHECK(has(reply, "ichg 1200mA* vreg 4100mV* iin 1000mA* vsysmin 3250mV* mppt on*"));
    }

    SECTION("remote: one setting back to default");
    CHECK(bq25798HandleCommand("bq ichg default", reply, sizeof(reply)));
    CHECK_EQ(chip.get16(0x03), defIchg / 10);
    CHECK_EQ(chip.get16(0x01), 410); // the others stay
    CHECK(fakeFs.files.count("/prefs/bq25798.bin"));

    SECTION("remote: reset -> firmware defaults, file removed, hardware values restored");
    CHECK(bq25798HandleCommand("bq reset", reply, sizeof(reply)));
    CHECK(has(reply, "ok: firmware defaults"));
    snprintf(expect, sizeof(expect), "ichg %umA vreg 4200mV iin 3000mA vsysmin 3500mV mppt on", defIchg);
    CHECK(has(reply, expect));
    CHECK_EQ(chip.get16(0x01), 420);
    CHECK_EQ(chip.regs[0x00] & 0x3F, 4);
    CHECK_EQ(chip.regs[0x10] & 0x07, 0); // configured again after REG_RST (watchdog off)
    CHECK(!fakeFs.files.count("/prefs/bq25798.bin"));

    SECTION("remote: a failed flash write is reported, the change still applies");
    fakeFs.failWrites = true;
    CHECK(bq25798HandleCommand("bq ichg 1000", reply, sizeof(reply)));
    CHECK(has(reply, "NOT saved"));
    CHECK_EQ(chip.get16(0x03), 100);
    fakeFs.failWrites = false;
    CHECK(bq25798HandleCommand("bq reset", reply, sizeof(reply)));

    SECTION("remote: charger not answering -> error, settings unchanged");
    chip.online = false;
    CHECK(bq25798HandleCommand("bq ichg 1300", reply, sizeof(reply)));
    CHECK(has(reply, "error: the charger did not accept it"));
    chip.online = true;
    CHECK(!fakeFs.files.count("/prefs/bq25798.bin"));
    CHECK(bq25798HandleCommand("bq status", reply, sizeof(reply)));
    CHECK(!has(reply, "*"));

    SECTION("remote: a corrupt settings file is ignored and removed at boot");
    {
        fakeFs.files["/prefs/bq25798.bin"] = std::vector<uint8_t>(bq25798::kSettingsRecordSize, 0x5A);
        chip.powerOnReset();
        setAdc(chip, 3900, 100, 18000, 50);
        logLines.clear();
        auto *rebooted = new BQ25798BatteryLevel();
        CHECK(rebooted->init());
        CHECK_EQ(chip.get16(0x03), defIchg / 10);
        CHECK(!fakeFs.files.count("/prefs/bq25798.bin"));
        bool warned = false;
        for (auto &l : logLines)
            warned |= l.find("saved settings are invalid") != std::string::npos;
        CHECK(warned);
    }

    SECTION("remote: worst-case status reply still fits one message");
    chip.regs[0x1F] = 0x08;
    chip.regs[0x20] = 0xFF;
    setAdc(chip, 4200, -32000, 24000, -32000);
    CHECK(bq25798HandleCommand("bq status", reply, sizeof(reply)));
    CHECK(has(reply, "too cold"));
    CHECK(has(reply, "FAULT"));
    CHECK(strlen(reply) < 200);
    chip.regs[0x1F] = 0;
    chip.regs[0x20] = 0;
}

// ---------------------------------------------------------------------------------------
// Cold charging: TS -> temperature, the on/off decision, the settings, and the adapter
// ---------------------------------------------------------------------------------------
/// TS % of REGN for a board temperature, with the board's network (inverse of tsPercentToCelsius)
static float tsPercentFor(float c, const bq25798::NtcNetwork &n = bq25798::NtcNetwork())
{
    const float rNtc = n.r25 * expf(n.beta * (1.0f / (c + 273.15f) - 1.0f / 298.15f));
    const float rLow = 1.0f / (1.0f / rNtc + 1.0f / n.rParallel);
    return 100.0f * rLow / (rLow + n.rTop);
}
static void setBoardTemp(FakeBQ25798 &chip, float c)
{
    chip.set16(0x3F, (uint16_t)lroundf(tsPercentFor(c) / 0.0976563f));
}
static bool near(float a, float b, float tol)
{
    return fabsf(a - b) <= tol;
}

static void testColdLogic()
{
    using namespace bq25798;

    SECTION("cold: TS % -> C matches the datasheet points with TI's reference network");
    {
        NtcNetwork ti; // datasheet: RT1 5.24 k, RT2 30.31 k, 103AT (B 3435)
        ti.rTop = 5240;
        ti.rParallel = 30310;
        ti.beta = 3435;
        float c = 99;
        // Beta model vs. the 103AT table: within ~1 C at these points
        CHECK(tsPercentToCelsius(73.3f, c, ti) && near(c, 0, 1.2f));   // VT1, 0 C
        CHECK(tsPercentToCelsius(68.4f, c, ti) && near(c, 10, 1.2f));  // TS_COOL default, 10 C
        CHECK(tsPercentToCelsius(44.8f, c, ti) && near(c, 45, 1.2f));  // TS_WARM default, 45 C
        CHECK(tsPercentToCelsius(34.2f, c, ti) && near(c, 60, 1.2f));  // VT5, 60 C
    }

    SECTION("cold: board network (5.1 k / 30 k / 10 k B3380)");
    {
        float c = 99;
        CHECK(tsPercentToCelsius(73.3f, c) && near(c, 1.6f, 0.3f)); // the chip's cold cutoff on this board
        CHECK(tsPercentToCelsius(72.0f, c) && near(c, 4.3f, 0.3f)); // and where it resumes
        CHECK(tsPercentToCelsius(tsPercentFor(-10), c) && near(c, -10, 0.05f));
        CHECK(tsPercentToCelsius(tsPercentFor(25), c) && near(c, 25, 0.05f));
        float prev = 200;
        bool falling = true;
        for (float p = 20; p < 84; p += 0.5f) {
            CHECK(tsPercentToCelsius(p, c));
            falling &= c < prev;
            prev = c;
        }
        CHECK(falling); // higher TS % = colder
        c = 42;
        CHECK(!tsPercentToCelsius(0, c));      // TS not measured
        CHECK(!tsPercentToCelsius(0.5f, c));   // shorted NTC
        CHECK(!tsPercentToCelsius(85.5f, c));  // open NTC: only R8 left (85.47 %)
        CHECK(!tsPercentToCelsius(84.0f, c));  // colder than -40 C: not believable
        CHECK(!tsPercentToCelsius(99.5f, c));
        CHECK(!tsPercentToCelsius(NAN, c));
        CHECK_EQ(c, 42); // untouched on failure
    }

    SECTION("cold: when cold mode starts and stops (hysteresis)");
    {
        ColdInputs in;
        in.enabled = true;
        in.inputPresent = true;
        in.tempValid = true;
        in.coldMinC = -10;
        auto at = [&](bool now, float c) {
            in.tempC = c;
            return nextColdActive(now, in);
        };
        CHECK(!at(false, 2.0f));   // still the chip's own range
        CHECK(at(false, 1.9f));    // starts just above the chip's cutoff
        CHECK(at(false, -5));
        CHECK(at(true, 4.9f));     // stays on until clearly warmer
        CHECK(!at(true, 5.1f));
        CHECK(at(true, -9.9f));    // down to coldmin
        CHECK(!at(true, -10.1f));  // below it: off
        CHECK(!at(false, -9.5f));  // and only back on 1 C above it
        CHECK(at(false, -8.9f));
        in.coldMinC = -40;         // a corrupt setting can't go below the -20 C floor
        CHECK(!at(true, -20.5f));
        CHECK(!at(false, -19.5f));
        CHECK(at(false, -18.9f));
        in.coldMinC = -10;
        in.tempC = -3;
        in.enabled = false;
        CHECK(!nextColdActive(true, in));
        in.enabled = true;
        in.inputPresent = false; // dark: nothing to charge from
        CHECK(!nextColdActive(true, in));
        in.inputPresent = true;
        in.tempValid = false;    // fail safe
        CHECK(!nextColdActive(true, in));
    }

    SECTION("cold: settings commands, limits and defaults");
    {
        Overrides cur;
        Settings def;
        Command c = parseCommand("bq cold off", cur, def, 1);
        CHECK(c.action == Action::Set && (c.next.mask & field::kColdCharge) && !c.next.values.coldCharge);
        CHECK(has(c.message, "cold off"));
        c = parseCommand("bq cold maybe", cur, def, 1);
        CHECK(c.action == Action::Error);
        c = parseCommand("bq coldmin -15", cur, def, 1);
        CHECK(c.action == Action::Set && c.next.values.coldMinC == -15);
        c = parseCommand("bq coldmin -20C", cur, def, 1);
        CHECK(c.action == Action::Set && c.next.values.coldMinC == -20);
        c = parseCommand("bq coldmin -21", cur, def, 1);
        CHECK(c.action == Action::Error && has(c.message, "-20 to 0"));
        c = parseCommand("bq coldmin 1", cur, def, 1);
        CHECK(c.action == Action::Error);
        c = parseCommand("bq coldmin -5.5", cur, def, 1);
        CHECK(c.action == Action::Error);
        c = parseCommand("bq coldmin", cur, def, 1);
        CHECK(c.action == Action::Error);
        c = parseCommand("bq coldma 200", cur, def, 1);
        CHECK(c.action == Action::Set && c.next.values.coldChargeMa == 200);
        c = parseCommand("bq coldma 0.05a", cur, def, 1);
        CHECK(c.action == Action::Set && c.next.values.coldChargeMa == 50);
        c = parseCommand("bq coldma 301", cur, def, 1);
        CHECK(c.action == Action::Error && has(c.message, "50-300 mA"));
        c = parseCommand("bq coldma 40", cur, def, 1);
        CHECK(c.action == Action::Error);
        c = parseCommand("bq coldmv 3.9v", cur, def, 1);
        CHECK(c.action == Action::Set && c.next.values.coldChargeMvPerCell == 3900);
        CHECK(has(c.message, "3900mV per cell"));
        c = parseCommand("bq coldmv 4200", cur, def, 1);
        CHECK(c.action == Action::Error && has(c.message, "3600-4100 mV per cell"));
        c = parseCommand("bq coldmv 3599", cur, def, 1);
        CHECK(c.action == Action::Error);

        c = parseCommand("bq tscool 5", cur, def, 1);
        CHECK(c.action == Action::Set && c.next.values.tsCool == 0 && has(c.message, "cool below 5C"));
        c = parseCommand("bq tscool 12", cur, def, 1);
        CHECK(c.action == Action::Error && has(c.message, "5, 10, 15 or 20"));
        c = parseCommand("bq tswarm 55", cur, def, 1);
        CHECK(c.action == Action::Set && c.next.values.tsWarm == 3 && has(c.message, "warm above 55C"));
        c = parseCommand("bq tswarm 60", cur, def, 1);
        CHECK(c.action == Action::Error); // can't move hot protection
        c = parseCommand("bq jeitac 0", cur, def, 1);
        CHECK(c.action == Action::Set && c.next.values.jeitaIsetC == 0 && has(c.message, "no charging when cool"));
        c = parseCommand("bq jeitac 40", cur, def, 1);
        CHECK(c.action == Action::Set && c.next.values.jeitaIsetC == 2 && has(c.message, "40% current when cool"));
        c = parseCommand("bq jeitah off", cur, def, 1);
        CHECK(c.action == Action::Set && c.next.values.jeitaIsetH == 0);
        c = parseCommand("bq jeitah 100", cur, def, 1);
        CHECK(c.action == Action::Set && c.next.values.jeitaIsetH == 3);
        c = parseCommand("bq jeitah 50", cur, def, 1);
        CHECK(c.action == Action::Error);
        c = parseCommand("bq jeitav off", cur, def, 1);
        CHECK(c.action == Action::Set && c.next.values.jeitaVset == 0 && has(c.message, "no charging when warm"));
        c = parseCommand("bq jeitav 100", cur, def, 1);
        CHECK(c.action == Action::Set && c.next.values.jeitaVset == 6 && has(c.message, "vreg -100mV"));
        c = parseCommand("bq jeitav 0", cur, def, 1);
        CHECK(c.action == Action::Set && c.next.values.jeitaVset == 7);
        c = parseCommand("bq jeitav 500", cur, def, 1);
        CHECK(c.action == Action::Error);

        Overrides changed;
        changed.mask = field::kTsCool | field::kMppt;
        changed.values.tsCool = 3;
        changed.values.mppt = false;
        c = parseCommand("bq tscool default", changed, def, 1);
        CHECK(c.action == Action::Set && c.next.mask == field::kMppt); // only that one bit cleared
        CHECK(has(c.message, "cool below 10C (default)"));
        c = parseCommand("bq cold default", changed, def, 1);
        CHECK(c.action == Action::Set && c.next.mask == (field::kTsCool | field::kMppt));

        c = parseCommand("bq help temp", cur, def, 1);
        CHECK(c.action == Action::HelpTemp);
        c = parseCommand("bq temp", cur, def, 1);
        CHECK(c.action == Action::Temp);
        c = parseCommand("bq temp 5", cur, def, 1);
        CHECK(c.action == Action::Error);
        CHECK(strlen(kHelpText) < 200);
        CHECK(strlen(kHelpTempText) < 200);
        CHECK(has(kHelpText, "help temp"));
        CHECK(has(kHelpTempText, "coldmin"));
        CHECK(has(kHelpTempText, "jeitav"));
    }

    SECTION("cold: flash record keeps every field; version-1 records still load");
    {
        Overrides o;
        o.mask = field::kAll;
        o.values.chargeVoltageMv = 4100;
        o.values.chargeCurrentMa = 1200;
        o.values.inputCurrentMa = 1000;
        o.values.minSystemMv = 3250;
        o.values.mppt = false;
        o.values.coldCharge = false;
        o.values.coldMinC = -17;
        o.values.coldChargeMa = 220;
        o.values.coldChargeMvPerCell = 3800;
        o.values.tsCool = 3;
        o.values.tsWarm = 0;
        o.values.jeitaIsetC = 2;
        o.values.jeitaIsetH = 1;
        o.values.jeitaVset = 6;
        uint8_t rec[kSettingsRecordSize];
        encodeOverrides(o, rec);
        Overrides b;
        CHECK(decodeOverrides(rec, sizeof(rec), 1, b));
        CHECK_EQ(b.mask, field::kAll);
        CHECK(!b.values.mppt && !b.values.coldCharge);
        CHECK_EQ(b.values.coldMinC, -17);
        CHECK_EQ(b.values.coldChargeMa, 220);
        CHECK_EQ(b.values.coldChargeMvPerCell, 3800);
        CHECK_EQ(b.values.tsCool, 3);
        CHECK_EQ(b.values.tsWarm, 0);
        CHECK_EQ(b.values.jeitaIsetC, 2);
        CHECK_EQ(b.values.jeitaIsetH, 1);
        CHECK_EQ(b.values.jeitaVset, 6);
        CHECK_EQ(b.values.minSystemMv, 3250);

        Overrides bad = o;
        bad.values.coldMinC = -25; // below the floor
        encodeOverrides(bad, rec);
        CHECK(!decodeOverrides(rec, sizeof(rec), 1, b));
        bad = o;
        bad.values.coldChargeMa = 500;
        encodeOverrides(bad, rec);
        CHECK(!decodeOverrides(rec, sizeof(rec), 1, b));
        bad = o;
        bad.values.jeitaIsetC = 4;
        encodeOverrides(bad, rec);
        CHECK(!decodeOverrides(rec, sizeof(rec), 1, b));

        // A record saved by the previous firmware (version 1, 18 bytes): ichg 1200, mppt off
        uint8_t v1[kSettingsRecordSizeV1] = {0x42, 0x51, 0x39, 0x38, 1, field::kChargeCurrent | field::kMppt, 0, 0,
                                             0, 0, 0xB0, 0x04, 0, 0, 0, 0, 0, 0};
        const uint16_t sum = fletcher16(v1, 16);
        v1[16] = (uint8_t)(sum & 0xFF);
        v1[17] = (uint8_t)(sum >> 8);
        Overrides old;
        CHECK(decodeOverrides(v1, sizeof(v1), 1, old));
        CHECK_EQ(old.mask, field::kChargeCurrent | field::kMppt);
        CHECK_EQ(old.values.chargeCurrentMa, 1200);
        CHECK(!old.values.mppt);
        CHECK(old.values.coldCharge == (BQ25798_COLD_CHARGE != 0)); // new fields: defaults
        v1[5] = 0x20; // a v1 record can't carry the new fields
        const uint16_t sum2 = fletcher16(v1, 16);
        v1[16] = (uint8_t)(sum2 & 0xFF);
        v1[17] = (uint8_t)(sum2 >> 8);
        CHECK(!decodeOverrides(v1, sizeof(v1), 1, old));
    }
}

static void testColdCharging()
{
    const unsigned defIchg = BQ25798_CHARGE_CURRENT_MA ? BQ25798_CHARGE_CURRENT_MA : 1000;
    char reply[200];

    FakeBQ25798 chip;
    Wire.dev = &chip;
    Wire.devAddr = 0x6B;
    setAdc(chip, 3700, 300, 18000, 100);
    chip.regs[0x1B] = 0x09; // panel in, power good
    chip.regs[0x1C] = 3 << 5;
    chip.regs[0x1D] = 0x01;
    fakeFs.files.clear();
    fakePower.lowBattery = false;
    CHECK(bq25798HandleCommand("bq reset", reply, sizeof(reply))); // clean slate, adopts this chip
    auto poll = [&]() {
        fakeMillis += BQ25798_POLL_INTERVAL_MS;
        bq25798Level.getBattVoltage();
    };
    auto logged = [&](const char *s) {
        for (auto &l : logLines)
            if (l.find(s) != std::string::npos)
                return true;
        return false;
    };
    poll();

#if BQ25798_COLD_CHARGE
    SECTION("cold adapter: warm board -> normal charging, watchdog off");
    setBoardTemp(chip, 20);
    poll();
    poll();
    CHECK(!bq25798Level.isColdCharging());
    CHECK_EQ(chip.regs[0x18] & 0x01, 0);
    CHECK_EQ(chip.regs[0x10] & 0x07, 0);
    CHECK_EQ(chip.get16(0x03), defIchg / 10);

    SECTION("cold adapter: below the chip's cutoff -> slow charge, TS ignored, watchdog on");
    logLines.clear();
    setBoardTemp(chip, -3);
    poll(); // reading of the conversion started last poll
    poll();
    CHECK(bq25798Level.isColdCharging());
    CHECK_EQ(chip.regs[0x18] & 0x01, 1);
    CHECK_EQ(chip.regs[0x10] & 0x07, 7);
    CHECK_EQ(chip.get16(0x03), BQ25798_COLD_CHARGE_MA / 10);
    CHECK_EQ(chip.get16(0x01), BQ25798_COLD_CHARGE_MV / 10);
    CHECK(logged("cold charging on (board -3C)"));

    SECTION("cold adapter: the watchdog is fed on every poll");
    chip.writes.clear();
    poll();
    bool fed = false;
    for (auto &w : chip.writes)
        fed |= w.first == 0x10 && (w.second & 0x08);
    CHECK(fed);
    CHECK(bq25798Level.isColdCharging());

    SECTION("cold adapter: status and temp replies");
    CHECK(bq25798HandleCommand("bq status", reply, sizeof(reply)));
    CHECK(has(reply, "board -3C cold charging"));
    CHECK(strlen(reply) < 200);
    CHECK(bq25798HandleCommand("bq temp", reply, sizeof(reply)));
    CHECK(has(reply, "board -3C"));
    CHECK(has(reply, "cold charging"));
    CHECK(has(reply, "cold on min -10C 100mA 4000mV/cell"));
    CHECK(has(reply, "cool<10C 20% warm>45C 100% -400mV"));
    CHECK(strlen(reply) < 200);

    SECTION("cold adapter: charger watchdog runs out (missed polls) -> config re-applied");
    chip.watchdogExpires();
    CHECK_EQ(chip.regs[0x18] & 0x01, 0); // the chip itself is safe again
    CHECK_EQ(chip.get16(0x03), 100);
    logLines.clear();
    poll();
    CHECK(logged("charger watchdog ran out"));
    CHECK(bq25798Level.isColdCharging()); // still cold: cold charging resumes
    CHECK_EQ(chip.regs[0x18] & 0x01, 1);
    CHECK_EQ(chip.get16(0x03), BQ25798_COLD_CHARGE_MA / 10);
    CHECK_EQ(chip.regs[0x10] & 0x07, 7);

    SECTION("cold adapter: commands change the cold values at once");
    CHECK(bq25798HandleCommand("bq coldma 200", reply, sizeof(reply)));
    CHECK(has(reply, "ok: coldma 200mA"));
    CHECK_EQ(chip.get16(0x03), 20);
    CHECK(bq25798HandleCommand("bq coldmv 3900", reply, sizeof(reply)));
    CHECK_EQ(chip.get16(0x01), 390);
    CHECK(bq25798HandleCommand("bq vreg 3800", reply, sizeof(reply))); // normal vreg lower than cold:
    CHECK_EQ(chip.get16(0x01), 380);                                    // cold never charges higher
    CHECK(bq25798HandleCommand("bq vreg default", reply, sizeof(reply)));
    CHECK_EQ(chip.get16(0x01), 390);
    CHECK(bq25798HandleCommand("bq coldmv 4500", reply, sizeof(reply)));
    CHECK(has(reply, "error"));
    CHECK_EQ(chip.get16(0x01), 390);
    CHECK(bq25798Level.isColdCharging());

    SECTION("cold adapter: bq cold off stops it at once (TS back on first)");
    chip.writes.clear();
    CHECK(bq25798HandleCommand("bq cold off", reply, sizeof(reply)));
    CHECK(has(reply, "ok: cold off, saved"));
    CHECK(!bq25798Level.isColdCharging());
    CHECK_EQ(chip.regs[0x18] & 0x01, 0);
    CHECK_EQ(chip.regs[0x10] & 0x07, 0);
    CHECK_EQ(chip.get16(0x03), defIchg / 10);
    CHECK_EQ(chip.get16(0x01), 420); // PROG default back (REG_RST)
    {
        int safeAt = -1, ichgAt = -1;
        for (size_t i = 0; i < chip.writes.size(); i++) {
            const auto &w = chip.writes[i];
            if (safeAt < 0 && ((w.first == 0x09 && (w.second & 0x40)) || (w.first == 0x18 && !(w.second & 0x01))))
                safeAt = (int)i;
            if (w.first == 0x04 && w.second == (uint8_t)((defIchg / 10) & 0xFF) && ichgAt < 0)
                ichgAt = (int)i; // the normal charge current goes back in
        }
        CHECK(safeAt >= 0 && (BQ25798_CHARGE_CURRENT_MA == 0 || ichgAt > safeAt)); // 0: REG_RST restores PROG
    }
    poll();
    poll();
    CHECK(!bq25798Level.isColdCharging()); // stays off while disabled
    CHECK(bq25798HandleCommand("bq cold on", reply, sizeof(reply)));
    CHECK(bq25798Level.isColdCharging());

    SECTION("cold adapter: warming up ends it only above +5 C");
    setBoardTemp(chip, 4.5f);
    poll();
    poll();
    CHECK(bq25798Level.isColdCharging());
    logLines.clear();
    setBoardTemp(chip, 6);
    poll();
    poll();
    CHECK(!bq25798Level.isColdCharging());
    CHECK(logged("cold charging off (warm enough)"));
    CHECK_EQ(chip.regs[0x18] & 0x01, 0);
    CHECK_EQ(chip.regs[0x10] & 0x07, 0);
    CHECK_EQ(chip.get16(0x03), defIchg / 10);

    SECTION("cold adapter: too cold (below coldmin) -> off, back on only 1 C above it");
    setBoardTemp(chip, -5);
    poll();
    poll();
    CHECK(bq25798Level.isColdCharging());
    setBoardTemp(chip, -10.6f);
    poll();
    poll();
    CHECK(!bq25798Level.isColdCharging());
    CHECK_EQ(chip.regs[0x18] & 0x01, 0);
    setBoardTemp(chip, -9.6f);
    poll();
    poll();
    CHECK(!bq25798Level.isColdCharging());
    setBoardTemp(chip, -8.5f);
    poll();
    poll();
    CHECK(bq25798Level.isColdCharging());
    CHECK(bq25798HandleCommand("bq coldmin -5", reply, sizeof(reply)));
    CHECK(!bq25798Level.isColdCharging()); // -8.5 C is now below the limit

    SECTION("cold adapter: invalid TS reading -> off (fail safe)");
    CHECK(bq25798HandleCommand("bq coldmin default", reply, sizeof(reply)));
    CHECK(bq25798Level.isColdCharging());
    chip.set16(0x3F, 0); // TS not measured
    poll();
    poll();
    CHECK(!bq25798Level.isColdCharging());
    CHECK_EQ(chip.regs[0x18] & 0x01, 0);
    CHECK(bq25798HandleCommand("bq temp", reply, sizeof(reply)));
    CHECK(has(reply, "temperature unknown"));
    chip.set16(0x3F, (uint16_t)lroundf(85.5f / 0.0976563f)); // open NTC
    poll();
    poll();
    CHECK(!bq25798Level.isColdCharging());

    SECTION("cold adapter: no panel -> no cold mode");
    setBoardTemp(chip, -3);
    chip.regs[0x1B] = 0x00;
    poll();
    poll();
    CHECK(!bq25798Level.isColdCharging());
    chip.regs[0x1B] = 0x09;
    poll();
    CHECK(bq25798Level.isColdCharging());

    SECTION("cold adapter: our own poll thread feeds the watchdog even if Meshtastic stops reading");
    {
        concurrency::OSThread *poller = nullptr;
        for (auto *th : concurrency::OSThread::all())
            if (!strcmp(th->name, "BQ25798"))
                poller = th;
        CHECK(poller != nullptr);
        CHECK_EQ(concurrency::OSThread::all().size(), 1); // only one, however often init runs
        if (poller) {
            chip.writes.clear();
            fakeMillis += BQ25798_OWN_POLL_INTERVAL_MS;
            CHECK_EQ(poller->runOnceForTest(), BQ25798_OWN_POLL_INTERVAL_MS);
            bool fedByThread = false;
            for (auto &w : chip.writes)
                fedByThread |= w.first == 0x10 && (w.second & 0x08);
            CHECK(fedByThread);
        }
    }

    SECTION("cold adapter: low-battery sleep checks keep cold charging and the watchdog fed");
    chip.writes.clear();
    setAdc(chip, 3300, 90, 17000, 30);
    setBoardTemp(chip, -3);
    CHECK(!bq25798Level.sunCheck());
    CHECK(bq25798Level.isColdCharging());
    fed = false;
    for (auto &w : chip.writes)
        fed |= w.first == 0x10 && (w.second & 0x08);
    CHECK(fed);

    SECTION("cold adapter: shutting down hands control back to the chip");
    notifyDeepSleep.notifyObservers(nullptr);
    CHECK(!bq25798Level.isColdCharging());
    CHECK_EQ(chip.regs[0x18] & 0x01, 0);
    CHECK_EQ(chip.regs[0x10] & 0x07, 0);

    SECTION("cold adapter: JEITA commands reach the chip and survive a chip reset");
    setBoardTemp(chip, 20);
    poll();
    poll();
    CHECK(bq25798HandleCommand("bq tscool 5", reply, sizeof(reply)));
    CHECK(bq25798HandleCommand("bq tswarm 50", reply, sizeof(reply)));
    CHECK(bq25798HandleCommand("bq jeitac 40", reply, sizeof(reply)));
    CHECK(bq25798HandleCommand("bq jeitah 20", reply, sizeof(reply)));
    CHECK(bq25798HandleCommand("bq jeitav 200", reply, sizeof(reply)));
    CHECK(has(reply, "ok: vreg -200mV when warm, saved"));
    CHECK_EQ(chip.regs[0x17], (5 << 5) | (1 << 3) | (2 << 1));
    CHECK_EQ(chip.regs[0x18] & 0xF0, (0 << 6) | (2 << 4));
    chip.powerOnReset();
    setAdc(chip, 3700, 300, 18000, 100);
    setBoardTemp(chip, 20);
    chip.regs[0x1B] = 0x09;
    chip.regs[0x1D] = 0x01;
    poll();
    CHECK_EQ(chip.regs[0x17], (5 << 5) | (1 << 3) | (2 << 1));
    CHECK_EQ(chip.regs[0x18] & 0xF0, 0x20);
    CHECK(bq25798HandleCommand("bq temp", reply, sizeof(reply)));
    CHECK(has(reply, "cool<5C* 40%* warm>50C* 20%* -200mV*"));
    chip.regs[0x1F] = 0x02; // the chip reports "warm"
    CHECK(bq25798HandleCommand("bq status", reply, sizeof(reply)));
    CHECK(has(reply, "warm, 20% current, vreg -200mV"));
    chip.regs[0x1F] = 0;

    SECTION("cold adapter: cold and JEITA settings come back after a reboot");
    {
        CHECK(bq25798HandleCommand("bq coldma 150", reply, sizeof(reply)));
        chip.powerOnReset();
        setAdc(chip, 3700, 300, 18000, 100);
        setBoardTemp(chip, -4);
        chip.regs[0x1B] = 0x09;
        chip.regs[0x1D] = 0x01;
        auto *rebooted = new BQ25798BatteryLevel(); // leaked on purpose: the test Observable keeps a pointer
        CHECK(rebooted->init());
        CHECK(rebooted->isColdCharging()); // first reading at init already decides
        CHECK_EQ(chip.get16(0x03), 15);
        CHECK_EQ(chip.regs[0x17], (5 << 5) | (1 << 3) | (2 << 1));
        CHECK(rebooted->handleCommand("bq temp", reply, sizeof(reply)));
        CHECK(has(reply, "150mA*"));
    }
    CHECK(bq25798HandleCommand("bq reset", reply, sizeof(reply)));
    CHECK_EQ(chip.regs[0x17], 0x7A);
#else
    (void)defIchg;
    (void)logged;
    SECTION("cold adapter: built without cold charging -> never active");
    setBoardTemp(chip, -3);
    poll();
    poll();
    CHECK(!bq25798Level.isColdCharging());
    CHECK_EQ(chip.regs[0x18] & 0x01, 0);
    CHECK(bq25798HandleCommand("bq cold on", reply, sizeof(reply)));
    CHECK(bq25798Level.isColdCharging()); // can still be switched on remotely
    CHECK(bq25798HandleCommand("bq reset", reply, sizeof(reply)));
    CHECK(!bq25798Level.isColdCharging());
#endif
}

int main()
{
    printf("BQ25798 driver tests\n");
    testDriver();
    testMeshtasticAdapter();
    testSettingsParser();
    testRemoteCommands();
    testColdLogic();
    testColdCharging();
    printf("\n%d checks, %d failures\n", checks, failures);
    if (failures)
        printf("BQ25798 tests FAILED\n");
    else
        printf("BQ25798 tests passed\n");
    return failures ? 1 : 0;
}
