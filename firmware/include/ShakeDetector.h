#pragma once
#include <Arduino.h>
#include <Wire.h>
#include <math.h>
#include "config.h"

// ==========================================
// QMI8658 Onboard IMU Shake Detector
// ==========================================
class ShakeDetector {
private:
    uint8_t _addr = 0;
    bool _ready = false;

    unsigned long _lastSampleAt = 0;
    unsigned long _lastShakeAt = 0;
    unsigned long _windowStartAt = 0;
    int _peakCount = 0;

    float _lastAx = 0.0f;
    float _lastAy = 0.0f;
    float _lastAz = 1.0f;
    float _lastDelta = 0.0f;

    static constexpr unsigned long SAMPLE_INTERVAL_MS = 25;    // 40 Hz polling
    static constexpr unsigned long SHAKE_WINDOW_MS    = 450;   // Window to count peaks
    static constexpr unsigned long SHAKE_COOLDOWN_MS  = 1500;  // Cooldown after trigger
    static constexpr float         SHAKE_THRESHOLD_G  = 0.85f; // |mag - 1g| threshold
    static constexpr int           REQUIRED_PEAKS     = 3;     // Peaks needed to trigger

    bool writeReg(uint8_t reg, uint8_t val) {
        Wire.beginTransmission(_addr);
        Wire.write(reg);
        Wire.write(val);
        return Wire.endTransmission() == 0;
    }

    bool readRegs(uint8_t reg, uint8_t *buf, size_t len) {
        Wire.beginTransmission(_addr);
        Wire.write(reg);
        if (Wire.endTransmission(false) != 0) return false;
        if (Wire.requestFrom((int)_addr, (int)len) != (int)len) return false;
        for (size_t i = 0; i < len; i++) {
            buf[i] = Wire.read();
        }
        return true;
    }

    bool probeAddress(uint8_t addr) {
        _addr = addr;
        uint8_t who = 0;
        if (!readRegs(0x00, &who, 1)) return false;
        return who == 0x05; // QMI8658 WHO_AM_I
    }

public:
    bool begin(int sda = IMU_SDA, int scl = IMU_SCL) {
        Wire.begin(sda, scl);
        Wire.setClock(400000);

        if (!probeAddress(0x6B) && !probeAddress(0x6A)) {
            _ready = false;
            Serial.println("[IMU] QMI8658 not found on I2C (0x6B/0x6A). Shake detector disabled.");
            return false;
        }

        // CTRL1 (0x02): 0x60 = auto-increment address + internal oscillator enabled
        writeReg(0x02, 0x60);
        // CTRL2 (0x03): 0x24 = +/- 8g range (4096 LSB/g), 250 Hz ODR
        writeReg(0x03, 0x24);
        // CTRL7 (0x08): 0x01 = enable accelerometer only
        writeReg(0x08, 0x01);

        _ready = true;
        Serial.printf("[IMU] QMI8658 initialized at 0x%02X (SDA=%d, SCL=%d)\n", _addr, sda, scl);
        return true;
    }

    bool isReady() const { return _ready; }
    float lastAx() const { return _lastAx; }
    float lastAy() const { return _lastAy; }
    float lastAz() const { return _lastAz; }
    float lastDelta() const { return _lastDelta; }

    // Returns true once when a shake gesture is detected
    bool update(unsigned long now) {
        if (!_ready) return false;
        if (now - _lastSampleAt < SAMPLE_INTERVAL_MS) return false;
        _lastSampleAt = now;

        uint8_t raw[6];
        if (!readRegs(0x35, raw, 6)) return false;

        int16_t rx = (int16_t)((raw[1] << 8) | raw[0]);
        int16_t ry = (int16_t)((raw[3] << 8) | raw[2]);
        int16_t rz = (int16_t)((raw[5] << 8) | raw[4]);

        // +/- 8g scale => 4096 LSB/g
        _lastAx = rx / 4096.0f;
        _lastAy = ry / 4096.0f;
        _lastAz = rz / 4096.0f;

        float mag = sqrtf(_lastAx * _lastAx + _lastAy * _lastAy + _lastAz * _lastAz);
        _lastDelta = fabsf(mag - 1.0f);

        if (now - _lastShakeAt < SHAKE_COOLDOWN_MS) {
            _peakCount = 0;
            return false;
        }

        if (_lastDelta >= SHAKE_THRESHOLD_G) {
            if (_peakCount == 0 || (now - _windowStartAt > SHAKE_WINDOW_MS)) {
                _windowStartAt = now;
                _peakCount = 1;
            } else {
                _peakCount++;
            }

            if (_peakCount >= REQUIRED_PEAKS) {
                _peakCount = 0;
                _lastShakeAt = now;
                Serial.printf("[IMU] SHAKE DETECTED! (delta=%.2fg)\n", _lastDelta);
                return true;
            }
        } else if (_peakCount > 0 && (now - _windowStartAt > SHAKE_WINDOW_MS)) {
            _peakCount = 0;
        }

        return false;
    }
};
