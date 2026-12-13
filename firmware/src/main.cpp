#include <Arduino.h>
#include <LovyanGFX.hpp>
#include <AnimatedGIF.h>
#include <Preferences.h>
#include <time.h>
#include <sys/time.h>

#include "config.h"
#include "LGFX_Config.h"
#include "pet_gifs.h"
#include "treat_sprites.h"
#include "wine_glass_sprite.h"
#include "PetState.h"
#include "Buzzer.h"
#include "ShakeDetector.h"

BuzzerManager buzzer(PIN_BUZZER);
ShakeDetector shakeDetector;

// ==========================================
// Framebuffer renderer
//
// Everything is drawn into a RAM sprite first, then pushed to the ST7789 in
// one operation. This removes the two classes of artifacts the old immediate
// renderer suffered from:
//   * flashing: partially drawn frames were visible on the panel
//   * ghosting: moving sprites were "erased" with a solid color over a GIF
//     frame, leaving holes when the GIF did not repaint that region
// ==========================================
#define FRAME_INTERVAL_MS 20
#define SAVE_INTERVAL_MS  30000

static LGFX lcd;
static lgfx::LGFX_Sprite scene(&lcd);
static uint16_t scenePixels[LCD_WIDTH * LCD_HEIGHT] __attribute__((aligned(4)));

static Preferences prefs;
static Pet pet;

// RGB565 colors used throughout the UI.
#define COLOR_PET_BG      0x9CD3
#define COLOR_BG          0x18E4
#define COLOR_WHITE       0xFFFF
#define COLOR_BLACK       0x0000
#define COLOR_HUNGER      0xFD00
#define COLOR_CLEAN       0x5EBF
#define COLOR_HAPPY       0xFA08
#define COLOR_ENERGY      0xFFE0
#define COLOR_BORDER      0x4A69
#define COLOR_RED         0xF800
#define COLOR_SOAP        0xFBB8
#define COLOR_SOAP_HI     0xFE19
#define COLOR_BUBBLE_RIM  0xF81F

static const int laneX[4] = {34, 91, 149, 206};

struct ButtonInput {
    uint8_t pin;
    bool lastState;
    bool currentState;
    unsigned long lastChange;
};

static ButtonInput buttons[4] = {
    {PIN_BTN_FEED,  HIGH, HIGH, 0},
    {PIN_BTN_WASH,  HIGH, HIGH, 0},
    {PIN_BTN_PLAY,  HIGH, HIGH, 0},
    {PIN_BTN_SLEEP, HIGH, HIGH, 0}
};

// ==========================================
// GIF layer: keeps a complete RGB565 canvas
//
// AnimatedGIF normally calls us with changed scanlines only. We apply those
// lines (including transparency and disposal-to-background) to our own full
// frame canvas. Because the whole canvas is redrawn every scene frame, no
// stale pixels can survive a move or a partial GIF update.
// ==========================================
class GifLayer {
public:
    uint16_t canvas[PET_GIF_W * PET_GIF_H];

    GifLayer()
        : decoder(), active(EMOTION_IDLE), loaded(false), firstLine(true),
          nextFrameAt(0), prevX1(0), prevY1(0), prevX2(PET_GIF_W - 1),
          prevY2(PET_GIF_H - 1), prevDisposal2(false),
          prevBackground(COLOR_PET_BG), curDisposal2(false),
          curBackground(COLOR_PET_BG), curX1(0), curY1(0), curX2(-1), curY2(-1),
          reopening(false)
    {}

    void begin() {
        instance = this;
        decoder.begin(GIF_PALETTE_RGB565_LE);
        clearCanvas(COLOR_PET_BG);
    }

    bool isLoaded() const { return loaded; }
    PetEmotion emotion() const { return active; }

    void open(PetEmotion emotionToOpen) {
        if (loaded) {
            decoder.close();
            loaded = false;
        }

        active = emotionToOpen;
        size_t length = 0;
        const uint8_t *data = dataFor(emotionToOpen, length);
        if (!data || length == 0) return;

        if (decoder.open(const_cast<uint8_t *>(data), (int)length, lineCallback)) {
            loaded = true;
            clearCanvas(COLOR_PET_BG);
            prevX1 = 0;
            prevY1 = 0;
            prevX2 = PET_GIF_W - 1;
            prevY2 = PET_GIF_H - 1;
            prevDisposal2 = false;
            decodeFrame();
        }
    }

    void update(unsigned long now) {
        if (loaded && now >= nextFrameAt) decodeFrame();
    }

    void draw(int x, int y) const {
        scene.pushImage(x, y, PET_GIF_W, PET_GIF_H, canvas);
    }

private:
    static GifLayer *instance;
    AnimatedGIF decoder;
    PetEmotion active;
    bool loaded;
    bool firstLine;
    unsigned long nextFrameAt;

    int prevX1, prevY1, prevX2, prevY2;
    bool prevDisposal2;
    uint16_t prevBackground;

    bool curDisposal2;
    uint16_t curBackground;
    int curX1, curY1, curX2, curY2;
    bool reopening;

    static void lineCallback(GIFDRAW *draw) {
        if (instance) instance->applyLine(draw);
    }

    static const uint8_t *dataFor(PetEmotion value, size_t &length) {
        switch (value) {
            case EMOTION_HAPPY:   length = gif_happy_len;   return gif_happy;
            case EMOTION_HUNGRY:  length = gif_hungry_len;  return gif_hungry;
            case EMOTION_DIRTY:   length = gif_dirty_len;   return gif_dirty;
            case EMOTION_EATING:  length = gif_eating_len;  return gif_eating;
            case EMOTION_WASHING: length = gif_washing_len; return gif_washing;
            case EMOTION_SLEEPING:length = gif_sleeping_len;return gif_sleeping;
            case EMOTION_SLEEPY:  length = gif_sleepy_len;  return gif_sleepy;
            case EMOTION_SQUINT:  length = gif_squint_len;  return gif_squint;
            case EMOTION_PLAYING: length = gif_playing_len; return gif_playing;
            case EMOTION_PLAY_LEFT: length = gif_play_left_len; return gif_play_left;
            case EMOTION_PLAY_RIGHT:length = gif_play_right_len;return gif_play_right;
            case EMOTION_IDLE:
            default:              length = gif_idle_len;    return gif_idle;
        }
    }

    void clearCanvas(uint16_t color) {
        for (int i = 0; i < PET_GIF_W * PET_GIF_H; i++) canvas[i] = color;
    }

    void fillCanvasRect(int x, int y, int w, int h, uint16_t color) {
        int x1 = constrain(x, 0, PET_GIF_W - 1);
        int y1 = constrain(y, 0, PET_GIF_H - 1);
        int x2 = constrain(x + w - 1, 0, PET_GIF_W - 1);
        int y2 = constrain(y + h - 1, 0, PET_GIF_H - 1);
        for (int row = y1; row <= y2; row++) {
            uint16_t *dest = &canvas[row * PET_GIF_W];
            for (int col = x1; col <= x2; col++) dest[col] = color;
        }
    }

    void applyLine(GIFDRAW *draw) {
        if (firstLine) {
            // Dispose the previous frame before drawing the new one.
            if (prevDisposal2 && prevX2 >= prevX1 && prevY2 >= prevY1) {
                fillCanvasRect(prevX1, prevY1,
                               prevX2 - prevX1 + 1, prevY2 - prevY1 + 1,
                               prevBackground);
            }
            firstLine = false;
            curX1 = PET_GIF_W;
            curY1 = PET_GIF_H;
            curX2 = -1;
            curY2 = -1;
            curDisposal2 = (draw->ucDisposalMethod == 2);
            curBackground = draw->pPalette
                          ? draw->pPalette[draw->ucBackground & 0xFF]
                          : COLOR_PET_BG;
        }

        int frameX = draw->iX;
        int frameY = draw->iY + draw->y;
        int width = draw->iWidth;

        curX1 = min(curX1, frameX);
        curX2 = max(curX2, frameX + width - 1);
        curY1 = min(curY1, frameY);
        curY2 = max(curY2, frameY);

        const uint8_t transparent = draw->ucHasTransparency
                                  ? draw->ucTransparent : 0xFF;
        for (int i = 0; i < width; i++) {
            int px = frameX + i;
            if (px < 0 || px >= PET_GIF_W || frameY < 0 || frameY >= PET_GIF_H) {
                continue;
            }
            uint8_t index = draw->pPixels[i];
            if (draw->ucHasTransparency && index == transparent) continue;
            canvas[frameY * PET_GIF_W + px] = draw->pPalette[index];
        }

        // Remember this frame's rectangle for the next frame's disposal.
        prevX1 = curX1;
        prevY1 = curY1;
        prevX2 = curX2;
        prevY2 = curY2;
        prevDisposal2 = curDisposal2;
        prevBackground = curBackground;
    }

    void decodeFrame() {
        firstLine = true;
        int delayMs = 0;
        int result = decoder.playFrame(true, &delayMs);
        if (result <= 0 && !reopening) {
            // End of animation: reopen so decoder state is fully reset.
            reopening = true;
            open(active);          // decodes the first frame itself
            reopening = false;
            return;
        }
        if (result <= 0) delayMs = 100;
        nextFrameAt = millis() + (unsigned long)max(1, delayMs);
    }
};

GifLayer *GifLayer::instance = nullptr;
GifLayer gifLayer;

// ==========================================
// Application state
// ==========================================
static AppMode mode = MODE_PET;
static int petDrawX = PET_GIF_X;
static int petDrawY = PET_GIF_Y;
static int petTargetX = PET_GIF_X;
static int petTargetY = PET_GIF_Y;
static float petFloatX = PET_GIF_X;
static float petFloatY = PET_GIF_Y;

static unsigned long lastRenderAt = 0;
static unsigned long lastSaveAt = 0;

static int gamesMenuIdx = 0;
static int careMenuIdx = 0;

int petDrawLane();

struct FeedState {
    bool active;
    int lane;
    int x;
    int y;
    int type;
    int speed;
    int spawned;
    int score;
    unsigned long nextSpawnAt;
    unsigned long lastMoveAt;
    unsigned long finishAt;
} feed;

struct WashState {
    bool bubbleActive;
    int currentBubble;
    int bubbleX;
    int bubbleY;
    int bubbleButton;
    int score;
    unsigned long wrongUntil;
    unsigned long finishAt;
    struct Spot { int x, y; bool active; } spots[8];
} wash;

struct PlayState {
    int roundsLeft;
    int score;
    int streak;
    int targetDirection;
    bool celebrating;
    unsigned long roundStartAt;
    unsigned long roundLimitMs;
    unsigned long celebrateUntil;
    unsigned long nextRoundAt;
} play;

struct WineState {
    int roundsLeft;
    float fillLevel;     // 0.0 to 100.0
    float targetLevel;   // 25.0 to 85.0
    bool pouring;
    bool settling;
    bool roundDone;
    unsigned long lastUpdateAt;
    unsigned long settleUntil;
    unsigned long nextRoundAt;
    int totalHappiness;
    char resultMsg[24];
    uint16_t resultColor;
    static const int SIM_W = 45;
    static const int SIM_H = 28;
    uint8_t grid[28][45]; // 0 = empty, 1 = wine, 2 = glass wall
    float spawnAccum;
} wine;

// ==========================================
// Persistence
// ==========================================
void savePetState() {
    prefs.begin("kekusis", false);
    prefs.putInt("hunger", pet.hunger);
    prefs.putInt("clean", pet.cleanliness);
    prefs.putInt("happy", pet.happiness);
    prefs.putInt("energy", pet.energy);
    prefs.putBool("sleep", pet.isSleeping);
    prefs.putInt("buz_vol", buzzer.getVolume());
    time_t nowSec = time(nullptr);
    if (nowSec > 100000) prefs.putULong("last_time", (unsigned long)nowSec);
    prefs.end();
}

void loadPetState() {
    prefs.begin("kekusis", false);
    pet.hunger = prefs.getInt("hunger", 85);
    pet.cleanliness = prefs.getInt("clean", 90);
    pet.happiness = prefs.getInt("happy", 85);
    pet.energy = prefs.getInt("energy", 95);
    pet.isSleeping = prefs.getBool("sleep", false);
    buzzer.setVolume(10);
    unsigned long lastSaved = prefs.getULong("last_time", 0);
    prefs.end();

    Serial.printf("[NVS] Loaded Kekusis: H:%d%% C:%d%% P:%d%% E:%d%% (Last Saved: %lu)\n",
                  pet.hunger, pet.cleanliness, pet.happiness, pet.energy, lastSaved);
}

// ==========================================
// ==========================================
// Drawing helpers (all target the framebuffer)
// ==========================================
void drawMeter(lgfx::LGFX_Sprite &g, int x, int y, int w, int h,
               int value, uint16_t color, const char *label) {
    // Compact, sleek rounded pill meter
    g.setTextColor(color);
    g.setTextSize(1);
    g.setCursor(x, y + 1);
    g.print(label);

    int barX = x + 8;
    int barW = w - 8;
    g.fillRoundRect(barX, y, barW, h, h / 2, 0x31A6); // Soft dark slot

    int fillW = (value * (barW - 2)) / 100;
    if (fillW > 0) {
        g.fillRoundRect(barX + 1, y + 1, max(3, fillW), h - 2, (h - 2) / 2, color);
    }
}

void drawStatusBar(lgfx::LGFX_Sprite &g) {
    // Four sleek, compact floating meters centered across the top
    drawMeter(g, 16, 6, 46, 8, pet.hunger, COLOR_HUNGER, "H");
    drawMeter(g, 70, 6, 46, 8, pet.cleanliness, COLOR_CLEAN, "C");
    drawMeter(g, 124, 6, 46, 8, pet.happiness, COLOR_HAPPY, "P");
    drawMeter(g, 178, 6, 46, 8, pet.energy, COLOR_ENERGY, "E");
}

void drawFooterButtons(lgfx::LGFX_Sprite &g, const char *labels[4], const uint16_t /*colors*/[4]) {
    // Fixed hardware button color coding: 1=Red, 2=Yellow, 3=Green, 4=Blue
    static const uint16_t btnColors[4] = {COLOR_RED, COLOR_ENERGY, 0x2EC9, COLOR_CLEAN};
    // Sleek minimal floating pill buttons at the very bottom (Y: 226 to 238)
    for (int i = 0; i < 4; i++) {
        int bx = 4 + i * 59;
        g.fillRoundRect(bx, 226, 55, 12, 3, 0x2124);
        g.setTextColor(btnColors[i]);
        g.setTextSize(1);
        g.setCursor(bx + 4, 228);
        g.print(i + 1);

        g.setTextColor(COLOR_WHITE);
        g.setCursor(bx + 14, 228);
        g.print(labels[i]);
    }
}

void drawFooter(lgfx::LGFX_Sprite &g) {
    if (mode != MODE_PET) return;
    static const char *labels[4] = {"GAMES", "CARE", "SET", "---"};
    static const uint16_t colors[4] = {COLOR_HAPPY, COLOR_HUNGER, COLOR_CLEAN, 0x6B4D};
    drawFooterButtons(g, labels, colors);
}

void drawSpeechBubble(lgfx::LGFX_Sprite &g, unsigned long now) {
    if (now >= pet.statusMsgEndTime || pet.statusMsg[0] == '\0') return;

    g.setTextColor(COLOR_BLACK);
    g.setTextSize(2); // 2x larger: 12x16 font, easily readable!

    int len = (int)strlen(pet.statusMsg);
    // If short enough to fit on one line (<= 19 chars -> <= 228px on 240px screen)
    if (len <= 19) {
        int tx = max(2, (LCD_WIDTH - len * 12) / 2);
        g.setCursor(tx, 206);
        g.print(pet.statusMsg);
        return;
    }

    // Split across two lines at the best space near the midpoint
    int mid = len / 2;
    int splitIdx = -1;
    for (int d = 0; d < len / 2; d++) {
        if (mid + d < len && pet.statusMsg[mid + d] == ' ') { splitIdx = mid + d; break; }
        if (mid - d >= 0 && pet.statusMsg[mid - d] == ' ') { splitIdx = mid - d; break; }
    }
    if (splitIdx <= 0 || splitIdx >= len - 1) {
        splitIdx = 18;
    }

    char line1[32];
    char line2[32];
    int l1 = min(splitIdx, 31);
    strncpy(line1, pet.statusMsg, l1);
    line1[l1] = '\0';

    const char *p2 = pet.statusMsg + splitIdx;
    while (*p2 == ' ') p2++;
    strncpy(line2, p2, sizeof(line2) - 1);
    line2[sizeof(line2) - 1] = '\0';

    int tx1 = max(2, (LCD_WIDTH - (int)strlen(line1) * 12) / 2);
    int tx2 = max(2, (LCD_WIDTH - (int)strlen(line2) * 12) / 2);

    g.setCursor(tx1, 190);
    g.print(line1);
    g.setCursor(tx2, 208);
    g.print(line2);
}

void drawGameHeader(lgfx::LGFX_Sprite &g, uint16_t color, const char *text) {
    // Pure text on fur background — no dark box, no dividing lines!
    g.setTextColor(color);
    g.setTextSize(2);
    g.setCursor(20, 4);
    g.print(text);
}

void drawTreat(lgfx::LGFX_Sprite &g) {
    if (!feed.active || feed.y < 20) return;
    int type = constrain(feed.type, 0, NUM_TREAT_TYPES - 1);
    const uint16_t *sprite = (const uint16_t *)pgm_read_ptr(&treat_sprites[type]);
    // 32x32 pixel art rendered 1.5x larger on the display (48x48) with fur-color chroma key
    g.pushImageRotateZoom(feed.x, feed.y,
                          TREAT_SPRITE_W / 2.0f, TREAT_SPRITE_H / 2.0f,
                          0.0f, 1.5f, 1.5f,
                          TREAT_SPRITE_W, TREAT_SPRITE_H,
                          sprite, (uint16_t)COLOR_TREAT_BG);
}

// ==========================================
// Particle & Visual Polish Effect System
// ==========================================
struct Particle {
    float x, y;
    float vx, vy;
    uint16_t color;
    uint8_t size;
    uint8_t life;
    uint8_t maxLife;
    uint8_t shape; // 0: Star sparkle, 1: Bubble splash ring, 2: Heart, 3: Sleep Z
};

static const int MAX_PARTICLES = 40;
static Particle particles[MAX_PARTICLES];

void spawnParticle(float x, float y, float vx, float vy, uint16_t color, uint8_t size, uint8_t life, uint8_t shape) {
    for (int i = 0; i < MAX_PARTICLES; i++) {
        if (particles[i].life == 0) {
            particles[i].x = x;
            particles[i].y = y;
            particles[i].vx = vx;
            particles[i].vy = vy;
            particles[i].color = color;
            particles[i].size = size;
            particles[i].life = life;
            particles[i].maxLife = life;
            particles[i].shape = shape;
            return;
        }
    }
}

void spawnBurst(float x, float y, uint16_t color, int count, uint8_t shape, float maxSpeed = 3.0f) {
    int actualCount = max(1, count / 2);
    for (int i = 0; i < actualCount; i++) {
        float angle = ((float)random(360)) * (3.14159f / 180.0f);
        float speed = 0.8f + ((float)random(100) / 100.0f) * maxSpeed;
        float vx = cosf(angle) * speed;
        float vy = sinf(angle) * speed - 0.7f; // slight upward lift
        uint8_t life = 14 + random(12);
        uint8_t size = 2 + random(3);
        spawnParticle(x, y, vx, vy, color, size, life, shape);
    }
}

void updateAndDrawParticles(lgfx::LGFX_Sprite &g) {
    for (int i = 0; i < MAX_PARTICLES; i++) {
        if (particles[i].life == 0) continue;

        Particle &p = particles[i];
        p.x += p.vx;
        p.y += p.vy;
        p.vy += 0.08f; // gentle gravity
        p.vx *= 0.94f; // soft air drag
        p.life--;

        int px = (int)p.x;
        int py = (int)p.y;
        if (px < 0 || px >= LCD_WIDTH || py < 0 || py >= LCD_HEIGHT) {
            p.life = 0;
            continue;
        }

        switch (p.shape) {
            case 0: { // Star sparkle (+) - 3x scaled
                int s = ((p.life > p.maxLife / 2) ? p.size : max(1, (int)p.size - 1)) * 3;
                g.fillRect(px - s, py - 1, s * 2 + 1, 3, p.color);
                g.fillRect(px - 1, py - s, 3, s * 2 + 1, p.color);
                g.fillRect(px - 1, py - 1, 3, 3, COLOR_WHITE);
                break;
            }
            case 1: { // Bubble droplet / ring - 3x scaled
                int r = p.size * 3;
                g.drawCircle(px, py, r, p.color);
                g.drawCircle(px, py, max(1, r - 1), p.color);
                g.fillCircle(px - max(1, r / 3), py - max(1, r / 3), 2, COLOR_WHITE);
                break;
            }
            case 2: { // Heart (<3) - 3x scaled
                g.fillCircle(px - 6, py - 3, 6, p.color);
                g.fillCircle(px + 6, py - 3, 6, p.color);
                g.fillTriangle(px - 12, py, px + 12, py, px, py + 12, p.color);
                g.fillCircle(px - 4, py - 5, 2, COLOR_WHITE);
                break;
            }
            case 3: { // Sleep Z - 3x scaled
                g.setTextColor(p.color);
                g.setTextSize(3);
                g.setCursor(px, py);
                g.print("z");
                break;
            }
        }
    }
}

void drawSoapSpots(lgfx::LGFX_Sprite &g) {
    for (int i = 0; i < 6; i++) {
        if (!wash.spots[i].active) continue;
        int x = wash.spots[i].x;
        int y = wash.spots[i].y;
        g.fillCircle(x, y, 8, COLOR_SOAP);
        g.fillCircle(x - 3, y - 2, 2, COLOR_WHITE);
        g.fillCircle(x + 4, y + 3, 1, COLOR_SOAP_HI);
    }
}

void drawWashBubble(lgfx::LGFX_Sprite &g, unsigned long now) {
    if (!wash.bubbleActive) return;
    int cx = wash.bubbleX;
    int cy = wash.bubbleY;

    // Organic shimmering pulse animation
    int pulse = (int)(sinf((float)now * 0.009f) * 2.0f);
    int r = 18 + pulse;

    g.drawCircle(cx, cy, r, COLOR_BUBBLE_RIM);
    g.fillCircle(cx, cy, r - 2, COLOR_SOAP);
    g.fillCircle(cx - 5, cy - 5, 3, COLOR_WHITE); // gloss highlight
    g.drawCircle(cx, cy, r - 2, COLOR_SOAP_HI);

    g.setTextColor(COLOR_WHITE);
    g.setTextSize(2);
    g.setCursor(cx - 5, cy - 7);
    g.print(wash.bubbleButton + 1);

    if (now < wash.wrongUntil) {
        g.drawCircle(cx, cy, r + 3, COLOR_RED);
        g.drawCircle(cx, cy, r + 4, COLOR_RED);
    }
}

void drawPlayArrows(lgfx::LGFX_Sprite &g) {
    if (play.celebrating || play.nextRoundAt != 0) return;

    // Arcade bounce animation inviting the player to hit the button
    int bounce = (millis() / 65) % 8;
    if (bounce > 4) bounce = 8 - bounce; // bounces 0, 1, 2, 3, 4, 3, 2, 1...

    if (play.targetDirection == 0) {
        // LEFT ARROW (Button 1): Solid filled vibrant arrow pointing LEFT
        int tipX = 8 - bounce;
        int baseY = 108;
        // Triangle head pointing left
        g.fillTriangle(tipX, baseY, tipX + 30, baseY - 26, tipX + 30, baseY + 26, COLOR_HAPPY);
        // Shaft extending to the right
        g.fillRect(tipX + 30, baseY - 12, 20, 25, COLOR_HAPPY);

        // Bold dark outline
        g.drawTriangle(tipX, baseY, tipX + 30, baseY - 26, tipX + 30, baseY + 26, COLOR_BLACK);
        g.drawRect(tipX + 30, baseY - 12, 20, 25, COLOR_BLACK);
        // Remove dividing line between triangle and shaft
        g.drawFastVLine(tipX + 30, baseY - 11, 23, COLOR_HAPPY);

        // Crisp white 3D highlight edge along top
        g.drawLine(tipX + 3, baseY, tipX + 28, baseY - 23, COLOR_WHITE);
        g.drawFastHLine(tipX + 31, baseY - 10, 17, COLOR_WHITE);

        // Indicator "[1]"
        g.setTextColor(COLOR_BLACK);
        g.setTextSize(1);
        g.setCursor(tipX + 34, baseY - 3);
        g.print("[1]");
    } else {
        // RIGHT ARROW (Button 2): Solid filled vibrant arrow pointing RIGHT
        int tipX = 232 + bounce;
        int baseY = 108;
        // Triangle head pointing right
        g.fillTriangle(tipX, baseY, tipX - 30, baseY - 26, tipX - 30, baseY + 26, COLOR_HAPPY);
        // Shaft extending to the left
        g.fillRect(tipX - 50, baseY - 12, 20, 25, COLOR_HAPPY);

        // Bold dark outline
        g.drawTriangle(tipX, baseY, tipX - 30, baseY - 26, tipX - 30, baseY + 26, COLOR_BLACK);
        g.drawRect(tipX - 50, baseY - 12, 20, 25, COLOR_BLACK);
        // Remove dividing line between triangle and shaft
        g.drawFastVLine(tipX - 30, baseY - 11, 23, COLOR_HAPPY);

        // Crisp white 3D highlight edge along top
        g.drawLine(tipX - 3, baseY, tipX - 28, baseY - 23, COLOR_WHITE);
        g.drawFastHLine(tipX - 48, baseY - 10, 17, COLOR_WHITE);

        // Indicator "[2]"
        g.setTextColor(COLOR_BLACK);
        g.setTextSize(1);
        g.setCursor(tipX - 48, baseY - 3);
        g.print("[2]");
    }
}

void drawPlayScore(lgfx::LGFX_Sprite &g) {
    g.setTextColor(COLOR_BLACK);
    g.setTextSize(2);
    g.setCursor(20, 212);
    g.printf("SCORE: %d / 3", play.score);
    if (play.celebrating || play.nextRoundAt != 0) {
        g.setTextSize(1);
        g.setCursor(166, 216);
        g.print(play.celebrating ? "YAY!" : "MISS!");
    }
}

void render(unsigned long now) {
    scene.fillScreen(COLOR_PET_BG);

    switch (mode) {
        case MODE_PET:
            drawStatusBar(scene);
            gifLayer.draw(petDrawX, petDrawY);
            drawSpeechBubble(scene, now);
            drawFooter(scene);
            break;

        case MODE_GAME_FEED:
            drawGameHeader(scene, COLOR_HUNGER, "FEED KEKUSIS!");
            scene.setTextColor(COLOR_BLACK);
            scene.setTextSize(2);
            scene.setCursor(48, 22);
            scene.printf("SCORE: %d / 8", feed.score);
            gifLayer.draw(petDrawX, petDrawY);
            drawTreat(scene);
            break;

        case MODE_GAME_WASH:
            drawGameHeader(scene, COLOR_CLEAN, "WASH KEKUSIS!");
            scene.setTextColor(COLOR_BLACK);
            scene.setTextSize(2);
            scene.setCursor(48, 22);
            scene.printf("SCRUB: %d / 6", wash.score);
            gifLayer.draw(petDrawX, petDrawY);
            drawSoapSpots(scene);
            drawWashBubble(scene, now);
            break;

        case MODE_GAME_PLAY:
            drawGameHeader(scene, COLOR_HAPPY, "MATCH KEKUSIS!");
            gifLayer.draw(petDrawX, petDrawY);
            drawPlayArrows(scene);
            drawPlayScore(scene);
            break;

        case MODE_GAME_WINE: {
            drawGameHeader(scene, COLOR_HAPPY, "WINE DATE!");
            // Draw Kekusis on the left side
            gifLayer.draw(-40, PET_GIF_Y);

            // Hand-drawn wine glass at (130, 62), size 90x115
            int glassX = 130, glassY = 62;
            int gx = glassX + WINE_GLASS_W / 2;
            int bowlTopY = glassY + WINE_BOWL_TOP;
            int bowlBotY = glassY + WINE_BOWL_BOT;
            int bowlH = bowlBotY - bowlTopY;

            // 2D Cellular Fluid Simulation rendering (2x2 px per cell)
            for (int sy = 0; sy < WineState::SIM_H; sy++) {
                int py = bowlTopY + sy * 2;
                for (int sx = 0; sx < WineState::SIM_W; sx++) {
                    if (wine.grid[sy][sx] != 1) continue;
                    int px = glassX + sx * 2;
                    bool topAir = (sy == 0 || wine.grid[sy - 1][sx] == 0);
                    uint16_t c = topAir ? 0xF810 : (sy > WineState::SIM_H * 2 / 3 ? 0x6002 : 0x9004);
                    scene.fillRect(px, py, 2, 2, c);
                }
            }

            // Pouring stream when pouring
            if (wine.pouring && !wine.roundDone) {
                scene.fillRect(gx - 2, 46, 4, max(4, bowlTopY - 46), 0xB806);
            }

            // Hand-drawn wine glass outline (explicitly skip transparent key)
            for (int ry = 0; ry < WINE_GLASS_H; ry++) {
                for (int rx = 0; rx < WINE_GLASS_W; rx++) {
                    uint16_t c = pgm_read_word(&wine_glass_sprite[ry * WINE_GLASS_W + rx]);
                    if (c != WINE_GLASS_TRANS) {
                        scene.drawPixel(glassX + rx, glassY + ry, c);
                    }
                }
            }

            // Target line
            int targetY = bowlBotY - (int)((wine.targetLevel / 100.0f) * bowlH);
            for (int dx = -38; dx <= 38; dx += 8) {
                scene.drawFastHLine(gx + dx, targetY, 5, COLOR_ENERGY);
            }
            scene.fillTriangle(gx - 44, targetY - 4, gx - 44, targetY + 4, gx - 36, targetY, COLOR_ENERGY);

            // Round & result banner
            scene.setTextColor(COLOR_WHITE);
            scene.setTextSize(1);
            scene.setCursor(10, 48);
            scene.printf("ROUND %d/3", 4 - wine.roundsLeft);

            if (wine.roundDone) {
                scene.fillRoundRect(16, 172, 118, 28, 6, 0x2124);
                scene.drawRoundRect(16, 172, 118, 28, 6, wine.resultColor);
                scene.setTextColor(wine.resultColor);
                scene.setTextSize(2);
                scene.setCursor(24, 179);
                scene.print(wine.resultMsg);
            }

            static const char *fLabels[4] = {"---", "SERVE", "POUR", "BACK"};
            static const uint16_t fColors[4] = {0, 0, 0, 0};
            drawFooterButtons(scene, fLabels, fColors);
            break;
        }

        case MODE_MENU_GAMES: {
            drawGameHeader(scene, COLOR_HAPPY, "GAMES");
            static const char *gameNames[2] = {"ARROW MATCH", "WINE DATE"};
            static const char *gameDesc[2]  = {"Match Kekusis arrows!", "Pour wine to his line!"};
            for (int i = 0; i < 2; i++) {
                int ry = 60 + i * 48;
                bool sel = (i == gamesMenuIdx);
                scene.fillRoundRect(16, ry, 208, 40, 8, sel ? COLOR_HAPPY : 0x2124);
                if (sel) scene.drawRoundRect(16, ry, 208, 40, 8, COLOR_WHITE);
                scene.setTextColor(COLOR_WHITE);
                scene.setTextSize(2);
                scene.setCursor(28, ry + 6);
                scene.print(gameNames[i]);
                scene.setTextColor(sel ? COLOR_WHITE : 0xBDF7);
                scene.setTextSize(1);
                scene.setCursor(28, ry + 26);
                scene.print(gameDesc[i]);
            }
            static const char *fLabels[4] = {"UP", "DOWN", "PLAY", "BACK"};
            static const uint16_t fColors[4] = {COLOR_CLEAN, COLOR_CLEAN, COLOR_HAPPY, COLOR_RED};
            drawFooterButtons(scene, fLabels, fColors);
            break;
        }

        case MODE_MENU_CARE: {
            drawGameHeader(scene, COLOR_HUNGER, "CARE");
            const char *sleepOpt = pet.isSleeping ? "WAKE UP" : "SLEEP (ZZZ)";
            const char *careNames[3] = {"FEED", "WASH", sleepOpt};
            for (int i = 0; i < 3; i++) {
                int ry = 60 + i * 48;
                bool sel = (i == careMenuIdx);
                scene.fillRoundRect(20, ry, 200, 38, 8, sel ? COLOR_HUNGER : 0x2124);
                if (sel) scene.drawRoundRect(20, ry, 200, 38, 8, COLOR_WHITE);
                scene.setTextColor(COLOR_WHITE);
                scene.setTextSize(2);
                scene.setCursor(34, ry + 11);
                scene.print(careNames[i]);
            }
            static const char *fLabels[4] = {"UP", "DOWN", "OK", "BACK"};
            static const uint16_t fColors[4] = {COLOR_CLEAN, COLOR_CLEAN, COLOR_HUNGER, COLOR_RED};
            drawFooterButtons(scene, fLabels, fColors);
            break;
        }

        case MODE_MENU_SETTINGS: {
            drawGameHeader(scene, COLOR_CLEAN, "SETTINGS");
            int vol = buzzer.getVolume();
            scene.fillRoundRect(16, 68, 208, 96, 10, 0x2124);
            scene.drawRoundRect(16, 68, 208, 96, 10, COLOR_CLEAN);
            scene.setTextColor(COLOR_WHITE);
            scene.setTextSize(2);
            scene.setCursor(32, 82);
            scene.print("BUZZER VOLUME");

            scene.setTextColor(vol == 0 ? COLOR_RED : COLOR_ENERGY);
            scene.setCursor(86, 106);
            if (vol == 0) scene.print("MUTED");
            else scene.printf("%d%%", vol);

            // Volume slider bar
            int barX = 32, barY = 134, barW = 176, barH = 14;
            scene.fillRoundRect(barX, barY, barW, barH, 5, 0x1082);
            int fillW = (barW * vol) / 100;
            if (fillW > 0) scene.fillRoundRect(barX, barY, fillW, barH, 5, COLOR_CLEAN);
            scene.drawRoundRect(barX, barY, barW, barH, 5, COLOR_WHITE);
            int knobX = barX + fillW;
            scene.fillCircle(constrain(knobX, barX + 5, barX + barW - 5), barY + barH / 2, 8, COLOR_WHITE);

            static const char *fLabels[4] = {"VOL+", "VOL-", "TEST", "BACK"};
            static const uint16_t fColors[4] = {COLOR_ENERGY, COLOR_HUNGER, COLOR_HAPPY, COLOR_RED};
            drawFooterButtons(scene, fLabels, fColors);
            break;
        }
    }

    // Dynamic particles & effects rendered smoothly over scene
    updateAndDrawParticles(scene);

    // One atomic update: the panel never sees a partially composed frame.
    scene.pushSprite(0, 0);
    lcd.waitDMA();               // scenePixels may be reused next frame
}

// ==========================================
// Minigame state machines (no blocking delays)
// ==========================================
void returnToPetMode(PetEmotion emotion, const char *message,
                     unsigned long messageMs, unsigned long overrideMs) {
    mode = MODE_PET;
    petTargetX = PET_GIF_X;
    petTargetY = PET_GIF_Y;
    pet.triggerEmotionOverride(emotion, overrideMs);
    pet.setStatus(message, messageMs);
    gifLayer.open(emotion);
    savePetState();
}

void startFeedGame() {
    mode = MODE_GAME_FEED;
    feed.lane = 1;
    feed.x = laneX[feed.lane];
    feed.y = 44;
    feed.spawned = 0;
    feed.score = 0;
    feed.active = false;
    feed.nextSpawnAt = millis() + 300;
    feed.lastMoveAt = millis();
    feed.finishAt = 0;
    petDrawX = laneX[feed.lane] - PET_GIF_W / 2;
    petDrawY = 88;
    gifLayer.open(EMOTION_IDLE);

    Serial.println("\n>>> MINIGAME: FAST FALLING TREATS STARTED <<<");
    Serial.println("Treats falling! Press [1], [2], [3], [4] to catch them!");
}

void updateFeedGame(unsigned long now) {
    if (feed.finishAt != 0 && now >= feed.finishAt) {
        bool success = feed.score >= 4;
        char summary[32];
        snprintf(summary, sizeof(summary), "Caught %d/%d! Yum!", feed.score, 8);
        returnToPetMode(success ? EMOTION_HAPPY : EMOTION_IDLE,
                        summary, 3000, 3500);
        return;
    }

    if (!feed.active && feed.spawned < 8 && now >= feed.nextSpawnAt) {
        feed.active = true;
        if (gifLayer.emotion() != EMOTION_IDLE) {
            gifLayer.open(EMOTION_IDLE);
        }
        int offset = 1 + random(3);
        feed.lane = (feed.lane < 0) ? random(4) : (feed.lane + offset) % 4;
        feed.x = laneX[feed.lane];
        feed.y = 44;
        feed.type = random(NUM_TREAT_TYPES);
        feed.speed = 3 + (feed.spawned / 4);
        feed.spawned++;
        feed.lastMoveAt = now;
        Serial.printf("-> Treat #%d falling in Lane %d! (Speed: %d)\n",
                      feed.spawned, feed.lane + 1, feed.speed);
    }

    if (!feed.active && feed.spawned >= 8 && feed.finishAt == 0) {
        feed.finishAt = now + 400;
    }

    if (!feed.active) return;

    unsigned long dt = now - feed.lastMoveAt;
    feed.lastMoveAt = now;
    if (dt > 50) dt = 50;                 // clamp after long serial/Task stalls
    int previousY = feed.y;
    feed.y += (feed.speed * (int)dt) / 16;

    bool crossedCatchBand = previousY <= 165 && feed.y >= 135;
    if (crossedCatchBand && feed.lane == petDrawLane()) {
        feed.active = false;
        feed.score++;
        pet.hunger = min(HUNGER_MAX, pet.hunger + 14);
        pet.happiness = min(HAPPINESS_MAX, pet.happiness + 8);
        pet.triggerEmotionOverride(EMOTION_EATING, 500);
        gifLayer.open(EMOTION_EATING);
        feed.nextSpawnAt = now + 160;
        buzzer.play(SND_FEED_CATCH);
        // Sparkle crumbs & hearts burst on delicious catch!
        spawnBurst(feed.x, 145, COLOR_ENERGY, 12, 0, 3.2f);
        spawnBurst(feed.x, 138, 0xFBB8, 6, 2, 1.8f);
        Serial.printf("-> YUM! Caught in Lane %d! Score: %d/%d\n",
                      feed.lane + 1, feed.score, 8);
    } else if (feed.y > 180) {
        feed.active = false;
        feed.nextSpawnAt = now + 140;
        Serial.printf("-> MISSED in Lane %d!\n", feed.lane + 1);
    }
}

int petDrawLane() {
    for (int i = 0; i < 4; i++) {
        if (petTargetX == laneX[i] - PET_GIF_W / 2) return i;
    }
    return -1;
}

void handleFeedInput(int button) {
    if (button < 0 || button > 3) return;
    petTargetX = laneX[button] - PET_GIF_W / 2;
    Serial.printf("-> Kekusis moved to Lane %d!\n", button + 1);
}

void spawnWashBubble() {
    wash.bubbleX = 30 + random(180);
    wash.bubbleY = 55 + random(100);
    wash.bubbleButton = random(4);
    wash.bubbleActive = true;
}

void startWashGame() {
    mode = MODE_GAME_WASH;
    wash.score = 0;
    wash.currentBubble = 0;
    wash.bubbleActive = false;
    wash.wrongUntil = 0;
    wash.finishAt = 0;
    for (int i = 0; i < 8; i++) wash.spots[i].active = false;
    petTargetX = PET_GIF_X;
    petTargetY = PET_GIF_Y;
    gifLayer.open(EMOTION_DIRTY);
    spawnWashBubble();

    Serial.println("\n>>> MINIGAME: BUBBLE SCRUB STARTED <<<");
    Serial.println("Pop 6 bubbles! Press the matching button [1-4]!");
}

void updateWashGame(unsigned long now) {
    if (wash.finishAt != 0 && now >= wash.finishAt) {
        pet.cleanliness = min(CLEANLINESS_MAX, pet.cleanliness + 50);
        pet.happiness = min(HAPPINESS_MAX, pet.happiness + 20);
        returnToPetMode(EMOTION_WASHING, "Squeaky clean!", 3500, 4000);
    }
}

void handleWashInput(int button) {
    if (!wash.bubbleActive || button < 0 || button > 3) return;

    if (button != wash.bubbleButton) {
        wash.wrongUntil = millis() + 140;
        buzzer.play(SND_WASH_WRONG);
        spawnBurst(wash.bubbleX, wash.bubbleY, COLOR_RED, 8, 0, 2.0f);
        Serial.printf("-> WRONG! Need button %d, got %d\n",
                      wash.bubbleButton + 1, button + 1);
        return;
    }

    wash.bubbleActive = false;
    wash.score++;
    wash.spots[wash.currentBubble].x = wash.bubbleX;
    wash.spots[wash.currentBubble].y = wash.bubbleY;
    wash.spots[wash.currentBubble].active = true;
    wash.currentBubble++;
    buzzer.play(SND_WASH_POP);

    // Soapy bubble splash and glimmer droplets!
    spawnBurst(wash.bubbleX, wash.bubbleY, COLOR_SOAP, 14, 1, 3.4f);
    spawnBurst(wash.bubbleX, wash.bubbleY, COLOR_SOAP_HI, 8, 0, 2.2f);

    Serial.printf("-> POPPED Bubble %d! (btn %d) (%d/%d done)\n",
                  wash.currentBubble, button + 1, wash.score, 6);

    if (wash.currentBubble >= 8) {
        wash.finishAt = millis() + 300;
        return;
    }
    spawnWashBubble();
}

void startPlayGame() {
    mode = MODE_GAME_PLAY;
    play.roundsLeft = 5;
    play.score = 0;
    play.streak = 0;
    play.targetDirection = random(2);
    play.celebrating = false;
    play.roundStartAt = millis();
    play.roundLimitMs = 2200;
    play.celebrateUntil = 0;
    play.nextRoundAt = 0;
    petTargetX = 0;
    petTargetY = PET_GIF_Y;
    gifLayer.open(play.targetDirection == 0 ? EMOTION_PLAY_LEFT
                                            : EMOTION_PLAY_RIGHT);

    Serial.println("\n>>> MINIGAME: PLAY STARTED <<<");
    Serial.println("Look at the arrow: [1] LEFT, [2] RIGHT!");
}

void advancePlayRound() {
    play.roundsLeft--;
    if (play.roundsLeft <= 0) {
        bool success = play.score >= 3;
        returnToPetMode(success ? EMOTION_HAPPY : EMOTION_IDLE,
                        success ? "You matched me! Yay!" : "Good try! Again soon!",
                        3500, 4000);
        return;
    }
    play.targetDirection = random(2);
    play.roundStartAt = millis();
    play.roundLimitMs = max(1100UL, play.roundLimitMs - 200UL);
    petTargetX = 0;
    gifLayer.open(play.targetDirection == 0 ? EMOTION_PLAY_LEFT
                                            : EMOTION_PLAY_RIGHT);
}

void updatePlayGame(unsigned long now) {
    if (play.celebrating && now >= play.celebrateUntil) {
        play.celebrating = false;
        advancePlayRound();
        return;
    }
    if (play.nextRoundAt != 0 && now >= play.nextRoundAt) {
        play.nextRoundAt = 0;
        advancePlayRound();
        return;
    }
    if (!play.celebrating && play.nextRoundAt == 0 && (now - play.roundStartAt >= play.roundLimitMs)) {
        play.streak = 0;
        play.nextRoundAt = now + 450;
        buzzer.play(SND_MATCH_MISS);
    }
}

void handlePlayInput(int button) {
    if (button > 1) return;
    if (play.celebrating || play.nextRoundAt != 0) return;

    if (button == play.targetDirection) {
        play.score++;
        play.celebrating = true;
        play.celebrateUntil = millis() + 450;
        gifLayer.open(EMOTION_HAPPY);
        buzzer.play(SND_MATCH_WIN);
        int ax = (button == 0) ? 28 : 212;
        spawnBurst(ax, 108, COLOR_HAPPY, 14, 0, 3.6f);
        spawnBurst(ax, 108, COLOR_ENERGY, 8, 2, 2.0f);
        Serial.printf("-> MATCH! Score: %d/3\n", play.score);
    } else {
        play.nextRoundAt = millis() + 500;
        buzzer.play(SND_MATCH_MISS);
        int ax = (button == 0) ? 28 : 212;
        spawnBurst(ax, 108, COLOR_RED, 8, 0, 2.2f);
        Serial.println("-> MISMATCH! Wrong direction.");
    }
}

void initWineGrid() {
    for (int sy = 0; sy < WineState::SIM_H; sy++) {
        int ry = WINE_BOWL_TOP + sy * 2;
        int lx = (ry < WINE_GLASS_H) ? (int8_t)pgm_read_byte(&wine_bowl_left[ry]) : 0;
        int rx = (ry < WINE_GLASS_H) ? (int8_t)pgm_read_byte(&wine_bowl_right[ry]) : -1;
        for (int sx = 0; sx < WineState::SIM_W; sx++) {
            int px = sx * 2;
            wine.grid[sy][sx] = (rx > lx && px >= lx && px <= rx) ? 0 : 2;
        }
    }
    wine.spawnAccum = 0.0f;
}

void startWineGame() {
    mode = MODE_GAME_WINE;
    wine.roundsLeft = 3;
    wine.fillLevel = 0.0f;
    wine.targetLevel = (float)(25 + random(61));
    wine.pouring = false;
    wine.settling = false;
    wine.roundDone = false;
    wine.lastUpdateAt = millis();
    wine.settleUntil = 0;
    wine.nextRoundAt = 0;
    wine.totalHappiness = 0;
    wine.resultMsg[0] = '\0';
    wine.resultColor = COLOR_WHITE;
    initWineGrid();
    gifLayer.open(EMOTION_IDLE);
    Serial.println("\n>>> MINIGAME: WINE DATE STARTED <<<");
    Serial.println("Hold [3] to POUR, press [2] to SERVE, [4] BACK!");
}

void advanceWineRound() {
    wine.roundsLeft--;
    if (wine.roundsLeft <= 0) {
        savePetState();
        bool great = wine.totalHappiness >= 20;
        char summary[32];
        snprintf(summary, sizeof(summary), "Date: +%d%% Happy!", wine.totalHappiness);
        returnToPetMode(great ? EMOTION_HAPPY : EMOTION_IDLE, summary, 3500, 4000);
        return;
    }
    wine.fillLevel = 0.0f;
    wine.targetLevel = (float)(25 + random(61));
    wine.pouring = false;
    wine.settling = false;
    wine.roundDone = false;
    wine.lastUpdateAt = millis();
    initWineGrid();
    gifLayer.open(EMOTION_IDLE);
}

void updateWineGame(unsigned long now) {
    if (wine.roundDone) {
        if (now >= wine.nextRoundAt) advanceWineRound();
        return;
    }
    if (wine.settling && now >= wine.settleUntil) {
        wine.settling = false;
        wine.roundDone = true;
        wine.nextRoundAt = now + 1200;

        // Measure actual settled fluid height from the 2D grid
        int topWineRow = WineState::SIM_H;
        for (int sy = 0; sy < WineState::SIM_H; sy++) {
            for (int sx = 0; sx < WineState::SIM_W; sx++) {
                if (wine.grid[sy][sx] == 1) {
                    topWineRow = sy;
                    break;
                }
            }
            if (topWineRow < WineState::SIM_H) break;
        }
        wine.fillLevel = 100.0f * (float)(WineState::SIM_H - topWineRow) / (float)WineState::SIM_H;

        float diff = fabsf(wine.fillLevel - wine.targetLevel);
        int gain = 1;
        if (diff <= 4.0f) {
            gain = 15;
            strncpy(wine.resultMsg, "PERFECT!", sizeof(wine.resultMsg));
            wine.resultColor = COLOR_HAPPY;
            gifLayer.open(EMOTION_HAPPY);
            buzzer.play(SND_MATCH_WIN);
            spawnBurst(175, 110, COLOR_HAPPY, 12, 2, 3.0f);
        } else if (diff <= 10.0f) {
            gain = 10;
            strncpy(wine.resultMsg, "GREAT!", sizeof(wine.resultMsg));
            wine.resultColor = COLOR_ENERGY;
            gifLayer.open(EMOTION_HAPPY);
            buzzer.play(SND_FEED_CATCH);
            spawnBurst(175, 110, COLOR_ENERGY, 10, 0, 2.8f);
        } else if (diff <= 20.0f) {
            gain = 5;
            strncpy(wine.resultMsg, "OKAY!", sizeof(wine.resultMsg));
            wine.resultColor = COLOR_CLEAN;
            gifLayer.open(EMOTION_SQUINT);
            buzzer.play(SND_WASH_POP);
        } else {
            gain = 1;
            strncpy(wine.resultMsg, wine.fillLevel > wine.targetLevel ? "TOO FULL!" : "TOO LOW!", sizeof(wine.resultMsg));
            wine.resultColor = COLOR_RED;
            gifLayer.open(EMOTION_SQUINT);
            buzzer.play(SND_MATCH_MISS);
            spawnBurst(175, 110, COLOR_RED, 8, 0, 2.2f);
        }
        pet.happiness = min(HAPPINESS_MAX, pet.happiness + gain);
        wine.totalHappiness += gain;
        return;
    }
    // Smooth hold-to-pour on physical button 3 (GPIO 12)
    bool btn3Held = (!wine.settling && digitalRead(buttons[2].pin) == LOW);
    if (btn3Held) wine.pouring = true;

    unsigned long dt = now - wine.lastUpdateAt;
    wine.lastUpdateAt = now;
    if (dt > 50) dt = 50;
    float dtSec = dt / 1000.0f;

    if (wine.pouring) {
        wine.fillLevel = min(100.0f, wine.fillLevel + 48.0f * dtSec);
        wine.spawnAccum += 320.0f * dtSec;
        while (wine.spawnAccum >= 1.0f) {
            wine.spawnAccum -= 1.0f;
            int sx = 21 + random(3);
            if (wine.grid[0][sx] == 0) wine.grid[0][sx] = 1;
        }
    }

    // 2D Cellular Fluid Simulation (gravity + diagonal + lateral flow)
    int tiltDir = 0;
    if (shakeDetector.isReady()) {
        if (shakeDetector.lastAx() > 0.15f) tiltDir = 1;
        else if (shakeDetector.lastAx() < -0.15f) tiltDir = -1;
    }

    for (int sy = WineState::SIM_H - 2; sy >= 0; sy--) {
        bool leftFirst = (tiltDir != 0) ? (tiltDir < 0) : (random(2) == 0);
        for (int i = 0; i < WineState::SIM_W; i++) {
            int sx = leftFirst ? i : (WineState::SIM_W - 1 - i);
            if (wine.grid[sy][sx] != 1) continue;

            if (wine.grid[sy + 1][sx] == 0) {
                wine.grid[sy + 1][sx] = 1;
                wine.grid[sy][sx] = 0;
            } else {
                int d1 = leftFirst ? -1 : 1;
                int d2 = -d1;
                if (sx + d1 >= 0 && sx + d1 < WineState::SIM_W && wine.grid[sy + 1][sx + d1] == 0) {
                    wine.grid[sy + 1][sx + d1] = 1;
                    wine.grid[sy][sx] = 0;
                } else if (sx + d2 >= 0 && sx + d2 < WineState::SIM_W && wine.grid[sy + 1][sx + d2] == 0) {
                    wine.grid[sy + 1][sx + d2] = 1;
                    wine.grid[sy][sx] = 0;
                } else if (sx + d1 >= 0 && sx + d1 < WineState::SIM_W && wine.grid[sy][sx + d1] == 0) {
                    wine.grid[sy][sx + d1] = 1;
                    wine.grid[sy][sx] = 0;
                } else if (sx + d2 >= 0 && sx + d2 < WineState::SIM_W && wine.grid[sy][sx + d2] == 0) {
                    wine.grid[sy][sx + d2] = 1;
                    wine.grid[sy][sx] = 0;
                }
            }
        }
    }
}

void handleWineInput(int button) {
    if (button == 3) {
        returnToPetMode(EMOTION_IDLE, "Date paused!", 1500, 0);
        return;
    }
    if (wine.roundDone || wine.settling) return;

    if (button == 2) {
        wine.pouring = !wine.pouring;
        return;
    }
    if (button == 1) {
        wine.pouring = false;
        wine.settling = true;
        wine.settleUntil = millis() + 600;
        buzzer.play(SND_BTN);
    }
}

// ==========================================
// Input handling
// ==========================================
void handleButtonPress(int button) {
    static unsigned long lastPress[4] = {0, 0, 0, 0};
    unsigned long now = millis();
    unsigned long minInterval = (mode == MODE_GAME_FEED) ? 35 : 100;
    if (now - lastPress[button] < minInterval) return;
    lastPress[button] = now;

    Serial.printf("[INPUT] Button %d triggered\n", button + 1);

    if (mode == MODE_GAME_FEED) {
        handleFeedInput(button);
        return;
    }
    if (mode == MODE_GAME_WASH) {
        handleWashInput(button);
        return;
    }
    if (mode == MODE_GAME_PLAY) {
        handlePlayInput(button);
        return;
    }
    if (mode == MODE_GAME_WINE) {
        handleWineInput(button);
        return;
    }
    if (mode == MODE_MENU_GAMES) {
        buzzer.play(SND_BTN);
        if (button == 0) gamesMenuIdx = (gamesMenuIdx + 1) % 2;
        else if (button == 1) gamesMenuIdx = (gamesMenuIdx + 1) % 2;
        else if (button == 2) {
            if (pet.isSleeping) {
                mode = MODE_PET;
                pet.setStatus("Kekusis is asleep!", 2000);
            } else if (gamesMenuIdx == 1) {
                startWineGame();
            } else if (pet.energy < 15) {
                buzzer.play(SND_ALERT);
                mode = MODE_PET;
                pet.setStatus("Too tired to play!", 2500);
            } else {
                startPlayGame();
            }
        } else if (button == 3) {
            mode = MODE_PET;
        }
        return;
    }
    if (mode == MODE_MENU_CARE) {
        buzzer.play(SND_BTN);
        if (button == 0) careMenuIdx = (careMenuIdx + 2) % 3;
        else if (button == 1) careMenuIdx = (careMenuIdx + 1) % 3;
        else if (button == 2) {
            if (careMenuIdx == 0) {
                if (pet.isSleeping) { mode = MODE_PET; pet.setStatus("Kekusis is asleep!", 2000); }
                else startFeedGame();
            } else if (careMenuIdx == 1) {
                if (pet.isSleeping) { mode = MODE_PET; pet.setStatus("Don't splash water!", 2000); }
                else startWashGame();
            } else {
                pet.isSleeping = !pet.isSleeping;
                pet.setStatus(pet.isSleeping ? "Goodnight! Zzz..." : "Good morning!",
                              pet.isSleeping ? 3000 : 2500);
                buzzer.play(pet.isSleeping ? SND_SLEEP : SND_WAKE);
                savePetState();
                mode = MODE_PET;
            }
        } else if (button == 3) {
            mode = MODE_PET;
        }
        return;
    }
    if (mode == MODE_MENU_SETTINGS) {
        if (button == 0) {
            buzzer.setVolume(buzzer.getVolume() + 10);
            buzzer.play(SND_BTN);
        } else if (button == 1) {
            buzzer.setVolume(buzzer.getVolume() - 10);
            buzzer.play(SND_BTN);
        } else if (button == 2) {
            buzzer.play(SND_MATCH_WIN);
        } else if (button == 3) {
            buzzer.play(SND_BTN);
            savePetState();
            mode = MODE_PET;
        }
        return;
    }

    switch (button) {
        case 0:
            buzzer.play(SND_BTN);
            gamesMenuIdx = 0;
            mode = MODE_MENU_GAMES;
            break;
        case 1:
            buzzer.play(SND_BTN);
            careMenuIdx = 0;
            mode = MODE_MENU_CARE;
            break;
        case 2:
            buzzer.play(SND_BTN);
            mode = MODE_MENU_SETTINGS;
            break;
        case 3:
            break;
    }
}

void pollButtons(unsigned long now) {
    for (int i = 0; i < 4; i++) {
        int reading = digitalRead(buttons[i].pin);
        // Instant leading-edge debounce: zero latency on button press
        if (reading == LOW && buttons[i].currentState == HIGH) {
            if (now - buttons[i].lastChange >= 20) {
                buttons[i].currentState = LOW;
                buttons[i].lastChange = now;
                handleButtonPress(i);
            }
        } else if (reading == HIGH && buttons[i].currentState == LOW) {
            if (now - buttons[i].lastChange >= 20) {
                buttons[i].currentState = HIGH;
                buttons[i].lastChange = now;
            }
        }
        buttons[i].lastState = reading;
    }
}

// ==========================================
// Serial command processor
// ==========================================
void printPetStatus() {
    static const char *names[] = {
        "IDLE", "HAPPY", "HUNGRY", "DIRTY", "EATING",
        "WASHING", "SLEEPING", "SLEEPY", "SQUINT", "PLAYING"
    };
    Serial.printf("\n[PET STATUS] Kekusis -> Hunger: %d%% | Clean: %d%% | "
                  "Happy: %d%% | Energy: %d%% | Mood: %s | Sleeping: %s\n",
                  pet.hunger, pet.cleanliness, pet.happiness, pet.energy,
                  names[pet.currentEmotion], pet.isSleeping ? "YES" : "NO");
}

void printHelp() {
    Serial.println("\n========== KEKUSIS TAMAGOTCHI COMMANDS ==========");
    Serial.println("  1..4 or btn1..btn4      : Emulate hardware buttons");
    Serial.println("  feed | wash | play       : Start a minigame");
    Serial.println("  sleep                    : Toggle sleep");
    Serial.println("  status                   : Print current stats & mood");
    Serial.println("  anim <name>              : Force an animation");
    Serial.println("  set <stat> <0-100>       : hunger|clean|happy|energy");
    Serial.println("  set stats <h> <c> <p> <e>");
    Serial.println("  TIME <epoch>             : Sync real-world clock");
    Serial.println("  sound on|off             : Enable/disable buzzer");
    Serial.println("  buttons | test buttons   : Check button pin states");
    Serial.println("  shake | imu              : Trigger shake / print IMU data");
    Serial.println("  buzzer <sfx>             : Play: btn catch pop wrong win miss sleep wake pet alert");
    Serial.println("  buzzer pin <gpio>        : Change buzzer GPIO pin");
    Serial.println("  save | help              : Save state / show this help");
    Serial.println("==================================================");
}

PetEmotion emotionFromName(const String &name) {
    if (name == "happy") return EMOTION_HAPPY;
    if (name == "hungry") return EMOTION_HUNGRY;
    if (name == "dirty") return EMOTION_DIRTY;
    if (name == "eating" || name == "eat") return EMOTION_EATING;
    if (name == "sleeping" || name == "sleep") return EMOTION_SLEEPING;
    if (name == "sleepy") return EMOTION_SLEEPY;
    if (name == "squint") return EMOTION_SQUINT;
    if (name == "washing" || name == "wash") return EMOTION_WASHING;
    if (name == "playing" || name == "play") return EMOTION_PLAYING;
    return EMOTION_IDLE;
}

void handleSerialCommands() {
    while (Serial.available()) {
        String cmd = Serial.readStringUntil('\n');
        cmd.trim();
        if (cmd.length() == 0) continue;

        if (cmd == "1" || cmd == "btn1" || cmd == "BTN1") handleButtonPress(0);
        else if (cmd == "2" || cmd == "btn2" || cmd == "BTN2") handleButtonPress(1);
        else if (cmd == "3" || cmd == "btn3" || cmd == "BTN3") handleButtonPress(2);
        else if (cmd == "4" || cmd == "btn4" || cmd == "BTN4") handleButtonPress(3);
        else if (cmd.equalsIgnoreCase("status")) printPetStatus();
        else if (cmd.equalsIgnoreCase("save")) {
            savePetState();
            Serial.println("State saved to NVS.");
        }
        else if (cmd.equalsIgnoreCase("help") || cmd == "?") printHelp();
        else if (cmd.equalsIgnoreCase("feed")) startFeedGame();
        else if (cmd.equalsIgnoreCase("wash")) startWashGame();
        else if (cmd.equalsIgnoreCase("play")) startPlayGame();
        else if (cmd.equalsIgnoreCase("sleep")) handleButtonPress(3);
        else if (cmd.startsWith("time ") || cmd.startsWith("TIME ")) {
            unsigned long epoch = strtoul(cmd.substring(5).c_str(), nullptr, 10);
            if (epoch <= 100000) continue;

            struct timeval tv = {(time_t)epoch, 0};
            settimeofday(&tv, nullptr);

            prefs.begin("kekusis", false);
            unsigned long lastSaved = prefs.getULong("last_time", 0);
            prefs.end();

            static bool synchronized = false;
            if (!synchronized && lastSaved > 0 && epoch > lastSaved) {
                Serial.printf("[TIME] Synced! Kekusis was powered down for %lu minutes.\n",
                              (epoch - lastSaved) / 60);
                pet.applyOfflineDecay(epoch - lastSaved);
            }
            synchronized = true;
            savePetState();
        }
        else if (cmd.startsWith("anim ") || cmd.startsWith("ANIM ")) {
            String name = cmd.substring(5);
            name.trim();
            name.toLowerCase();
            PetEmotion emotion = emotionFromName(name);
            mode = MODE_PET;
            petDrawX = PET_GIF_X;
            petDrawY = PET_GIF_Y;
            pet.triggerEmotionOverride(emotion, 20000);
            gifLayer.open(emotion);
            Serial.printf("Playing animation: %s\n", name.c_str());
            printPetStatus();
        }
        else if (cmd.startsWith("set stats ")) {
            int h, c, p, e;
            if (sscanf(cmd.substring(10).c_str(), "%d %d %d %d", &h, &c, &p, &e) == 4) {
                pet.hunger = constrain(h, 0, 100);
                pet.cleanliness = constrain(c, 0, 100);
                pet.happiness = constrain(p, 0, 100);
                pet.energy = constrain(e, 0, 100);
                savePetState();
                printPetStatus();
            }
        }
        else if (cmd.startsWith("set hunger ")) {
            pet.hunger = constrain(cmd.substring(11).toInt(), 0, 100);
            savePetState();
        }
        else if (cmd.startsWith("set clean ")) {
            pet.cleanliness = constrain(cmd.substring(10).toInt(), 0, 100);
            savePetState();
        }
        else if (cmd.startsWith("set happy ")) {
            pet.happiness = constrain(cmd.substring(10).toInt(), 0, 100);
            savePetState();
        }
        else if (cmd.startsWith("set energy ")) {
            pet.energy = constrain(cmd.substring(11).toInt(), 0, 100);
            savePetState();
        }
        else if (cmd.startsWith("sound ")) {
            String arg = cmd.substring(6);
            arg.trim();
            buzzer.setEnabled(arg.equalsIgnoreCase("on"));
            Serial.printf("[BUZZER] Sound %s\n", buzzer.isEnabled() ? "ON" : "OFF");
        }
        else if (cmd.startsWith("buzzer pin ")) {
            int pin = cmd.substring(11).toInt();
            buzzer.setPin(pin);
            Serial.printf("[BUZZER] Pin set to %d\n", pin);
        }
        else if (cmd.startsWith("buzzer ")) {
            String sfx = cmd.substring(7);
            sfx.trim();
            sfx.toLowerCase();
            if      (sfx == "btn")    buzzer.play(SND_BTN);
            else if (sfx == "catch")  buzzer.play(SND_FEED_CATCH);
            else if (sfx == "pop")    buzzer.play(SND_WASH_POP);
            else if (sfx == "wrong")  buzzer.play(SND_WASH_WRONG);
            else if (sfx == "win")    buzzer.play(SND_MATCH_WIN);
            else if (sfx == "miss")   buzzer.play(SND_MATCH_MISS);
            else if (sfx == "sleep")  buzzer.play(SND_SLEEP);
            else if (sfx == "wake")   buzzer.play(SND_WAKE);
            else if (sfx == "pet")    buzzer.play(SND_PET);
            else if (sfx == "alert")  buzzer.play(SND_ALERT);
            else Serial.printf("[BUZZER] Unknown sfx: %s\n", sfx.c_str());
        }
        else if (cmd.equalsIgnoreCase("shake")) {
            if (mode == MODE_PET) {
                if (pet.isSleeping) {
                    buzzer.play(SND_ALERT);
                    pet.setStatus("Zzz... stop shaking!", 2200);
                } else {
                    pet.happiness = min(HAPPINESS_MAX, pet.happiness + 3);
                    pet.triggerEmotionOverride(EMOTION_SQUINT, 2000);
                    gifLayer.open(EMOTION_SQUINT);
                    pet.setStatus("Whoa! Everything's spinning!", 2200);
                    buzzer.play(SND_ALERT);
                    spawnBurst(120, 110, COLOR_HAPPY, 12, 0, 3.2f);
                    savePetState();
                }
            }
        }
        else if (cmd.equalsIgnoreCase("imu")) {
            if (shakeDetector.isReady()) {
                Serial.printf("[IMU] ax=%.2fg ay=%.2fg az=%.2fg delta=%.2fg\n",
                              shakeDetector.lastAx(), shakeDetector.lastAy(),
                              shakeDetector.lastAz(), shakeDetector.lastDelta());
            } else {
                Serial.println("[IMU] Not initialized.");
            }
        }
        else if (cmd.equalsIgnoreCase("buttons") || cmd.equalsIgnoreCase("btns")) {
            Serial.printf("[BUTTONS RAW] [1/GPIO%d]=%s [2/GPIO%d]=%s [3/GPIO%d]=%s [4/GPIO%d]=%s\n",
                          buttons[0].pin, digitalRead(buttons[0].pin) == LOW ? "LOW(PRESSED)" : "HIGH(IDLE)",
                          buttons[1].pin, digitalRead(buttons[1].pin) == LOW ? "LOW(PRESSED)" : "HIGH(IDLE)",
                          buttons[2].pin, digitalRead(buttons[2].pin) == LOW ? "LOW(PRESSED)" : "HIGH(IDLE)",
                          buttons[3].pin, digitalRead(buttons[3].pin) == LOW ? "LOW(PRESSED)" : "HIGH(IDLE)");
        }
        else if (cmd.equalsIgnoreCase("test buttons") || cmd.equalsIgnoreCase("test btns")) {
            Serial.println("--- MONITORING BUTTON PINS FOR 5 SECONDS (press buttons now) ---");
            unsigned long start = millis();
            int lastR[4] = {-1, -1, -1, -1};
            while (millis() - start < 5000) {
                bool changed = false;
                int r[4];
                for (int i = 0; i < 4; i++) {
                    r[i] = digitalRead(buttons[i].pin);
                    if (r[i] != lastR[i]) changed = true;
                }
                if (changed) {
                    for (int i = 0; i < 4; i++) lastR[i] = r[i];
                    Serial.printf("RAW PINS: [14]=%d [13]=%d [12]=%d [11]=%d\n", r[0], r[1], r[2], r[3]);
                }
                delay(20);
            }
            Serial.println("--- BUTTON MONITOR FINISHED ---");
        }
        else {
            Serial.printf("Unknown command: '%s'. Type 'help' for options.\n", cmd.c_str());
        }
    }
}

// ==========================================
// Setup / main loop
// ==========================================
void setup() {
    Serial.begin(115200);
    delay(200);

    Serial.println("\n==========================================");
    Serial.println("       KEKUSIS TAMAGOTCHI INITIALIZING    ");
    Serial.println("==========================================");

    for (int i = 0; i < 4; i++) pinMode(buttons[i].pin, INPUT_PULLUP);
    Serial.printf("[BUTTONS] Active LOW: [1]=GPIO%d [2]=GPIO%d [3]=GPIO%d [4]=GPIO%d\n",
                  buttons[0].pin, buttons[1].pin, buttons[2].pin, buttons[3].pin);
    buzzer.begin();
    shakeDetector.begin();

    lcd.init();
    lcd.setRotation(0);
    lcd.setColorDepth(16);

    scene.setColorDepth(16);
    scene.setBuffer(scenePixels, LCD_WIDTH, LCD_HEIGHT);
    // Firmware sprite/GIF tables are host-order RGB565. Tell LovyanGFX to
    // interpret raw uint16_t buffers that way when blitting into the sprite.
    scene.setSwapBytes(true);
    scene.setTextSize(1);

    gifLayer.begin();
    pet.init();
    loadPetState();
    gifLayer.open(pet.currentEmotion);

    render(millis());
    lastRenderAt = millis();
    printHelp();
    printPetStatus();
    Serial.println("Display initialized (240x240 ST7789, LovyanGFX, framebuffered).");
}

void loop() {
    unsigned long now = millis();

    buzzer.update(now);
    handleSerialCommands();
    pollButtons(now);

    // Smooth pet tweening & gentle breathing bob
    petFloatX += (petTargetX - petFloatX) * 0.32f;
    petFloatY += (petTargetY - petFloatY) * 0.32f;
    int bobY = (mode == MODE_PET && !pet.isSleeping) ? (int)(sinf(now * 0.0045f) * 3.0f) : 0;
    petDrawX = (int)roundf(petFloatX);
    petDrawY = (int)roundf(petFloatY) + bobY;

    if (shakeDetector.update(now) && mode == MODE_PET) {
        if (pet.isSleeping) {
            buzzer.play(SND_ALERT);
            pet.setStatus("Zzz... stop shaking!", 2200);
        } else {
            pet.happiness = min(HAPPINESS_MAX, pet.happiness + 3);
            pet.triggerEmotionOverride(EMOTION_SQUINT, 2000);
            gifLayer.open(EMOTION_SQUINT);
            pet.setStatus("Whoa! Everything's spinning!", 2200);
            buzzer.play(SND_ALERT);
            spawnBurst(120, 110, COLOR_HAPPY, 12, 0, 3.2f);
            savePetState();
        }
    }

    if (mode == MODE_GAME_FEED) {
        updateFeedGame(now);
    } else if (mode == MODE_GAME_WASH) {
        updateWashGame(now);
    } else if (mode == MODE_GAME_PLAY) {
        updatePlayGame(now);
    } else if (mode == MODE_GAME_WINE) {
        updateWineGame(now);
    } else {
        pet.update(now);
        if (pet.currentEmotion != gifLayer.emotion()) {
            gifLayer.open(pet.currentEmotion);
        }
    }

    gifLayer.update(now);

    if (now - lastRenderAt >= FRAME_INTERVAL_MS) {
        lastRenderAt = now;
        render(now);
    }

    if (now - lastSaveAt >= SAVE_INTERVAL_MS) {
        lastSaveAt = now;
        savePetState();
    }
}
