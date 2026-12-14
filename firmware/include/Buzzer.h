#pragma once
#include <Arduino.h>
#include "config.h"

// ==========================================
// Sound Effects (Simplified, Zero-Lag Beeper)
// ==========================================
enum SoundEffect {
    SND_NONE = 0,
    SND_BTN,
    SND_FEED_CATCH,
    SND_WASH_POP,
    SND_WASH_WRONG,
    SND_MATCH_WIN,
    SND_MATCH_MISS,
    SND_SLEEP,
    SND_WAKE,
    SND_PET,
    SND_ALERT
};

class BuzzerManager {
private:
    int _pin;
    bool _enabled;
    int _volume; // 0..100

    uint8_t _stage;       // 0 = idle, 1 = first beep, 2 = gap, 3 = second beep
    uint16_t _gapMs;
    uint16_t _secondMs;
    uint16_t _secondFreq;
    unsigned long _until;

    void hwOn() {
        if (_pin >= 0 && _enabled && _volume > 0) {
            uint32_t duty = (uint32_t)(128L + ((_volume * 127L) / 100L));
            ledcWrite(_pin, duty);
        }
    }

    void hwOff() {
        if (_pin >= 0) ledcWrite(_pin, 0);
    }

    void emitPcAudio(uint16_t freq, uint16_t durMs) {
        if (_enabled && _volume > 0 && Serial && Serial.availableForWrite() >= 24) {
            Serial.printf("[SND] %u %u\n", freq, durMs);
        }
    }

    void startBeep(uint16_t freq, uint16_t ms, uint16_t gapMs = 0,
                   uint16_t secondFreq = 0, uint16_t secondMs = 0) {
        if (!_enabled || _volume == 0) {
            hwOff();
            _stage = 0;
            return;
        }
        hwOn();
        emitPcAudio(freq, ms);
        _stage = 1;
        _gapMs = gapMs;
        _secondFreq = secondFreq;
        _secondMs = secondMs;
        _until = millis() + ms;
    }

public:
    BuzzerManager(int pin = PIN_BUZZER)
        : _pin(pin), _enabled(true), _volume(10),
          _stage(0), _gapMs(0), _secondMs(0), _secondFreq(0), _until(0) {}

    void begin() {
        if (_pin >= 0) {
            ledcAttach(_pin, 2000, 8);
            hwOff();
        }
    }

    void setEnabled(bool en) {
        _enabled = en;
        if (!_enabled) { hwOff(); _stage = 0; }
    }

    bool isEnabled() const { return _enabled; }
    int getPin() const { return _pin; }

    void setVolume(int vol) {
        _volume = constrain(vol, 0, 100);
        if (_volume == 0) { hwOff(); _stage = 0; }
    }

    int getVolume() const { return _volume; }

    void setPin(int pin) {
        if (_pin >= 0) hwOff();
        _pin = pin;
        begin();
    }

    void play(SoundEffect sfx) {
        switch (sfx) {
            case SND_BTN:        startBeep(2200, 12); break;
            case SND_WASH_POP:   startBeep(1175, 16); break;
            case SND_FEED_CATCH: startBeep(1318, 32); break;
            case SND_WASH_WRONG: startBeep(180,  85); break;
            case SND_PET:        startBeep(1568, 25); break;
            case SND_MATCH_WIN:  startBeep(1318, 35, 30, 1975, 70); break;
            case SND_MATCH_MISS: startBeep(370,  55, 35, 240,  85); break;
            case SND_SLEEP:      startBeep(784,  40, 40, 523,  70); break;
            case SND_WAKE:       startBeep(523,  30, 30, 1046, 60); break;
            case SND_ALERT:      startBeep(1480, 35, 35, 1480, 40); break;
            default: break;
        }
    }

    void update(unsigned long now) {
        if (_stage == 0 || now < _until) return;
        if (_stage == 1) {
            hwOff();
            if (_secondMs > 0) {
                _stage = 2;
                _until = now + _gapMs;
            } else {
                _stage = 0;
            }
        } else if (_stage == 2) {
            hwOn();
            emitPcAudio(_secondFreq, _secondMs);
            _stage = 3;
            _until = now + _secondMs;
        } else {
            hwOff();
            _stage = 0;
        }
    }
};

extern BuzzerManager buzzer;
