#pragma once
#include <Arduino.h>
#include "config.h"

// ==========================================
// Sound Effects & Melodies
// ==========================================
enum SoundEffect {
    SND_NONE = 0,
    SND_BTN,          // Quick 2200Hz click blip
    SND_FEED_CATCH,   // Happy ascending 3-note munch arpeggio
    SND_WASH_POP,     // Bubbly pitch-shift pop
    SND_WASH_WRONG,   // Low error buzz
    SND_MATCH_WIN,    // 4-note victory chime (C6-E6-G6-C7)
    SND_MATCH_MISS,   // 2-note sad descending buzz
    SND_SLEEP,        // Gentle 3-note lullaby
    SND_WAKE,         // Cheery 3-note morning wake chirp
    SND_PET,          // Cute high chirp / purr
    SND_ALERT         // Attention alert beep
};

struct BuzzerNote {
    uint16_t freq;     // Frequency in Hz (0 = pause/rest)
    uint16_t duration; // Duration in ms
};

class BuzzerManager {
private:
    int _pin;
    bool _enabled;
    int _volume; // 0..100
    const BuzzerNote* _currentMelody;
    int _melodyLen;
    int _currentNoteIdx;
    unsigned long _noteUntil;
    bool _noteActive;

    void stopHardware() {
        if (_pin >= 0) {
            ledcWrite(_pin, 0);
        }
        _noteActive = false;
    }

    void playNoteDirect(uint16_t freq, uint16_t duration) {
        // 1. Hardware active buzzer output (if pin is valid, enabled, and volume > 0)
        if (_pin >= 0 && _enabled && _volume > 0) {
            if (freq > 0) {
                // Active buzzer needs ~50% duty (128) minimum to oscillate; map 1..100% -> 128..255
                uint32_t duty = (uint32_t)(128L + ((_volume * 127L) / 100L));
                ledcWrite(_pin, duty);
                _noteActive = true;
            } else {
                stopHardware();
            }
        } else {
            stopHardware();
        }
        // 2. Broadcast over Serial for PC Controller emulator (if audible)
        if (_enabled && _volume > 0) {
            Serial.printf("[SND] %u %u\n", freq, duration);
        }
    }

public:
    BuzzerManager(int pin = PIN_BUZZER)
        : _pin(pin), _enabled(true), _volume(10), _currentMelody(nullptr),
          _melodyLen(0), _currentNoteIdx(0), _noteUntil(0), _noteActive(false) {}

    void begin() {
        if (_pin >= 0) {
            ledcAttach(_pin, 2000, 8);
            stopHardware();
        }
        static bool taskStarted = false;
        if (!taskStarted) {
            taskStarted = true;
            xTaskCreate([](void *arg) {
                BuzzerManager *self = (BuzzerManager *)arg;
                while (true) {
                    self->update(millis());
                    vTaskDelay(pdMS_TO_TICKS(5));
                }
            }, "buzzer_task", 2048, this, 2, nullptr);
        }
    }

    void setEnabled(bool en) {
        _enabled = en;
        if (!_enabled) stopHardware();
    }

    bool isEnabled() const { return _enabled; }
    int getPin() const { return _pin; }

    void setVolume(int vol) {
        _volume = constrain(vol, 0, 100);
        if (_volume == 0) stopHardware();
    }

    int getVolume() const { return _volume; }

    void setPin(int pin) {
        if (_pin >= 0) noTone(_pin);
        _pin = pin;
        begin();
    }

    void play(SoundEffect sfx) {
        static const BuzzerNote sfxBtn[]        = { {2200, 15} };
        static const BuzzerNote sfxFeedCatch[]  = { {988, 25}, {0, 35}, {1760, 45} };
        static const BuzzerNote sfxWashPop[]    = { {1175, 20} };
        static const BuzzerNote sfxWashWrong[]  = { {180, 140} };
        static const BuzzerNote sfxMatchWin[]   = { {1046, 30}, {0, 35}, {1318, 30}, {0, 35}, {1568, 30}, {0, 35}, {2093, 120} };
        static const BuzzerNote sfxMatchMiss[]  = { {370, 70}, {0, 60}, {260, 150} };
        static const BuzzerNote sfxSleep[]      = { {784, 45}, {0, 70}, {523, 95} };
        static const BuzzerNote sfxWake[]       = { {523, 25}, {0, 30}, {659, 25}, {0, 30}, {1046, 75} };
        static const BuzzerNote sfxPet[]        = { {1318, 20}, {0, 30}, {1760, 40} };
        static const BuzzerNote sfxAlert[]      = { {1480, 45}, {0, 45}, {1480, 45} };

        switch (sfx) {
            case SND_BTN:        playSequence(sfxBtn, 1); break;
            case SND_FEED_CATCH: playSequence(sfxFeedCatch, 3); break;
            case SND_WASH_POP:   playSequence(sfxWashPop, 1); break;
            case SND_WASH_WRONG: playSequence(sfxWashWrong, 1); break;
            case SND_MATCH_WIN:  playSequence(sfxMatchWin, 7); break;
            case SND_MATCH_MISS: playSequence(sfxMatchMiss, 3); break;
            case SND_SLEEP:      playSequence(sfxSleep, 3); break;
            case SND_WAKE:       playSequence(sfxWake, 5); break;
            case SND_PET:        playSequence(sfxPet, 3); break;
            case SND_ALERT:      playSequence(sfxAlert, 3); break;
            default: break;
        }
    }

    void playSequence(const BuzzerNote* melody, int count) {
        if (!melody || count <= 0) return;
        _currentMelody = melody;
        _melodyLen = count;
        _currentNoteIdx = 0;

        playNoteDirect(_currentMelody[0].freq, _currentMelody[0].duration);
        _noteUntil = millis() + _currentMelody[0].duration + 8;
    }

    void playTone(uint16_t freq, uint16_t duration) {
        _currentMelody = nullptr;
        _melodyLen = 0;
        playNoteDirect(freq, duration);
        _noteUntil = millis() + duration;
    }

    void update(unsigned long now) {
        if (_currentMelody && _currentNoteIdx < _melodyLen - 1) {
            if (now >= _noteUntil) {
                _currentNoteIdx++;
                playNoteDirect(_currentMelody[_currentNoteIdx].freq, _currentMelody[_currentNoteIdx].duration);
                _noteUntil = now + _currentMelody[_currentNoteIdx].duration + 8;
            }
        } else if (_currentMelody && _currentNoteIdx >= _melodyLen - 1 && now >= _noteUntil) {
            _currentMelody = nullptr;
            _melodyLen = 0;
            if (_noteActive) stopHardware();
        } else if (!_currentMelody && _noteActive && now >= _noteUntil) {
            stopHardware();
        }
    }
};

extern BuzzerManager buzzer;
