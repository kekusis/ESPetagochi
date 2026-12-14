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
#include "game_sprites.h"
#include "face_parts.h"
#include "fishing_sprites.h"
#include "bug_sprites.h"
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
#define FRAME_INTERVAL_MS 33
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
#define COLOR_PAPER       0xFFFD
#define COLOR_BLACK       0x0000
#define COLOR_HUNGER      0xFD00
#define COLOR_CLEAN       0x5EBF
#define COLOR_HAPPY       0xFA08
#define COLOR_ENERGY      0xFFE0
#define COLOR_BORDER      0x4A69
#define COLOR_RED         0xF800
#define COLOR_GREEN       0x2EC9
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
static float petAngle = 0.0f;
static float petTargetAngle = 0.0f;
static float petDrawAngle = 0.0f;
static float petWobbleAmp = 0.0f;
static float petWobbleFreq = 0.022f;
static unsigned long petWobbleUntil = 0;

void triggerPetTween(float angleKick, float yKick, float wobbleAmp, unsigned long wobbleMs, float wobbleFreq = 0.024f) {
    petAngle += angleKick;
    petFloatY += yKick;
    petWobbleAmp = wobbleAmp;
    petWobbleFreq = wobbleFreq;
    petWobbleUntil = millis() + wobbleMs;
}

static unsigned long lastRenderAt = 0;
static unsigned long lastSaveAt = 0;
static unsigned long inputUnlockAt = 0;

static int gamesMenuIdx = 0;
static int careMenuIdx = 0;

int petDrawLane();

struct FeedState {
    bool active;
    bool isGolden;
    bool isHazard;
    int lane;
    int x;
    int y;
    int type;
    int speed;
    int spawned;
    int score;
    int combo;
    unsigned long nextSpawnAt;
    unsigned long lastMoveAt;
    unsigned long finishAt;
} feed;

struct WashState {
    int phase;            // 0 = SCRUB (build foam), 1 = RINSE (aim shower to clear foam)
    float foam;           // 0..100
    float showerX;        // 24..216
    float showerTargetX;  // smooth tween target
    int score;            // dirt/foam cleared count
    unsigned long lastUpdateAt;
    unsigned long lastScrubAt;
    unsigned long finishAt;
    struct FoamPuff { int x, y, r; bool active; } puffs[8];
} wash;

struct PlayState {
    static const int MAX_SEQ = 8;
    int seq[8];
    int seqLen;
    int showIdx;
    int inputIdx;
    int score;
    int activePad;
    bool showing;
    bool roundDone;
    unsigned long stepAt;
    unsigned long padOffAt;
    unsigned long nextRoundAt;
} play;

struct WineState {
    int roundsLeft;
    float fillLevel;     // 0.0 to 100.0
    float targetLevel;   // 25.0 to 85.0
    bool pouring;
    bool hasPoured;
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

struct BugSlot {
    bool active;
    uint8_t kind; // 0 = fly, 1 = butterfly, 2 = spiky bomb
    uint16_t wingCol1;
    uint16_t wingCol2;
    unsigned long spawnAt;
    unsigned long hideAt;
    unsigned long bonkUntil;
};

struct BugState {
    int score;
    int combo;
    unsigned long startAt;
    unsigned long nextSpawnAt;
    BugSlot slots[4];
} bugs;

struct FishState {
    int phase;          // 0=READY, 1=WAITING, 2=BITE!, 3=REELING, 4=CAUGHT
    int castsLeft;
    int score;
    int fishType;
    float tension;      // 0..100
    float progress;     // 0..100
    unsigned long phaseUntil;
    unsigned long lastUpdateAt;
    char msg[24];
} fish;

struct PropState {
    uint8_t kind;       // 0=none, 1=yarn ball, 2=butterfly, 3=fly
    float x, y, vx, vy, baseY;
    uint16_t col1, col2;
    unsigned long endAt;
    unsigned long nextAt;
} prop = {0, 0, 0, 0, 0, 100.0f, 0, 0, 0, 12000};

static int equippedHat = 0; // 0=none, 1=red, 2=yellow, 3=green, 4=blue
static uint32_t fishMask = 0;
static int fishdexIdx = 0;

struct FishInfo {
    const char *name;
    const char *rarity;
    uint16_t rarityCol;
    uint16_t weight;
    int pts;
    const char *desc;
};

static const FishInfo FISH_CATALOG[10] = {
    {"Puntius Carp",  "COMMON",   COLOR_GREEN,  40, 15, "Chill river buddy."},
    {"Goldie",        "COMMON",   COLOR_ENERGY, 40, 15, "Shiny & slightly lost."},
    {"Brook Trout",   "COMMON",   COLOR_CLEAN,  36, 20, "Loves cold puddles."},
    {"Silver Dace",   "UNCOMMON", COLOR_WHITE,  24, 25, "Fast little glint."},
    {"Coral Tang",    "UNCOMMON", COLOR_HUNGER, 22, 25, "Bright reef diva."},
    {"Striped Perch", "UNCOMMON", COLOR_HAPPY,  20, 30, "Sporty lake stripes."},
    {"Puffer Pal",    "RARE",     COLOR_SOAP_HI,12, 40, "Do not poke!"},
    {"Clownfish",     "RARE",     COLOR_RED,    10, 45, "Tells terrible jokes."},
    {"Koi Prince",    "EPIC",     COLOR_ENERGY,  5, 65, "Royal pond energy."},
    {"Cosmic Koi",    "MYTHIC",   COLOR_BUBBLE_RIM, 2, 100, "Glows in the dark?!"}
};

struct MazeState {
    int level;
    float bx, by; // ball center relative to (16, 50) playfield (0..208, 0..160)
    float vx, vy;
    float zeroAx, zeroAy;
    float filtTx, filtTy;
    int score;
    unsigned long startAt;
    unsigned long lastUpdateAt;
    unsigned long hurtUntil;
    uint8_t grid[10][13]; // 0=floor, 1=wall, 2=pit, 3=goal, 4=start
} maze;

// Micro-expressions & idle wandering for expressive Kekusis
static FacePartId microEyes = FACE_IDLE;
static FacePartId microMouth = FACE_IDLE;
static unsigned long microUntil = 0;
static unsigned long nextMicroAt = 4000;
static unsigned long nextWanderAt = 3000;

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
    prefs.putInt("hat", equippedHat);
    prefs.putUInt("fish_mask", fishMask);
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
    equippedHat = constrain(prefs.getInt("hat", 0), 0, 4);
    fishMask = prefs.getUInt("fish_mask", 0);
    unsigned long lastSaved = prefs.getULong("last_time", 0);
    prefs.end();

    Serial.printf("[NVS] Loaded Kekusis: H:%d%% C:%d%% P:%d%% E:%d%% (Last Saved: %lu)\n",
                  pet.hunger, pet.cleanliness, pet.happiness, pet.energy, lastSaved);
}

// ==========================================
// ==========================================
// Drawing helpers (all target the framebuffer)
// Scuffed, minimal WigglePaint hand-drawn style
// ==========================================
static uint8_t uiWig = 0;

void drawWiggleRect(lgfx::LGFX_Sprite &g, int x, int y, int w, int h,
                    uint16_t fillCol, uint16_t borderCol = COLOR_BLACK) {
    int ox = uiWig ? 1 : 0;
    int oy = uiWig ? -1 : 0;
    if (fillCol != COLOR_PET_BG) {
        g.fillRoundRect(x + ox, y + oy, w, h, 6, fillCol);
    }
    // Scuffed double-pass wobbly ink outline
    g.drawRoundRect(x + ox, y + oy, w, h, 6, borderCol);
    g.drawLine(x + 6, y + oy, x + w - 6, y + oy + uiWig, borderCol);
}

void drawMeter(lgfx::LGFX_Sprite &g, int x, int y, int w, int h,
               int value, uint16_t color, const char *label) {
    g.setTextSize(1);
    g.setTextColor(COLOR_BLACK);
    g.setCursor(x, y);
    g.print(label);

    int barX = x + 9;
    int barW = w - 9;
    int fillW = (value * (barW - 2)) / 100;
    if (fillW > 0) {
        g.fillRect(barX + 1, y + 1, max(2, fillW), h - 2, color);
    }
    g.drawRect(barX, y + (uiWig ? 0 : 0), barW, h, COLOR_BLACK);
}

void drawStatusBar(lgfx::LGFX_Sprite &g) {
    // Minimal scuffed bars at top so Kekusis' face owns the screen
    drawMeter(g, 14, 6, 48, 7, pet.hunger, COLOR_HUNGER, "H");
    drawMeter(g, 68, 6, 48, 7, pet.cleanliness, COLOR_CLEAN, "C");
    drawMeter(g, 122, 6, 48, 7, pet.happiness, COLOR_HAPPY, "P");
    drawMeter(g, 176, 6, 48, 7, pet.energy, COLOR_ENERGY, "E");
}

void drawFooterButtons(lgfx::LGFX_Sprite &g, const char *labels[4], const uint16_t /*colors*/[4]) {
    // Fixed hardware button color coding: 1=Red, 2=Yellow, 3=Green, 4=Blue
    static const uint16_t btnColors[4] = {COLOR_RED, COLOR_ENERGY, COLOR_GREEN, COLOR_CLEAN};
    // Minimal scuffed ink labels + colored doodle dots directly on background
    for (int i = 0; i < 4; i++) {
        int bx = 6 + i * 59;
        g.fillCircle(bx + 4, 230, 4, btnColors[i]);
        g.drawCircle(bx + 4, 230, 4, COLOR_BLACK);
        g.setTextColor(COLOR_BLACK);
        g.setTextSize(1);
        g.setCursor(bx + 11, 227);
        g.print(labels[i]);
    }
}

void drawFooter(lgfx::LGFX_Sprite &g) {
    if (mode != MODE_PET) return;
    static const char *labelsNormal[4] = {"GAMES", "CARE", "SET", "NUDGE"};
    static const char *labelsSleep[4]  = {"GAMES", "CARE", "SET", "WAKE"};
    static const uint16_t colors[4] = {COLOR_HAPPY, COLOR_HUNGER, COLOR_CLEAN, 0x6B4D};
    drawFooterButtons(g, pet.isSleeping ? labelsSleep : labelsNormal, colors);
}

void drawSpeechBubble(lgfx::LGFX_Sprite &g, unsigned long now) {
    if (now >= pet.statusMsgEndTime || pet.statusMsg[0] == '\0') return;

    int len = (int)strlen(pet.statusMsg);
    int wy = uiWig ? -1 : 0;
    // Light wobbly WigglePaint speech bubble
    g.fillRoundRect(10, 184 + wy, 220, 34, 8, COLOR_PAPER);
    g.drawRoundRect(10, 184 + wy, 220, 34, 8, COLOR_BLACK);
    g.fillTriangle(114, 184 + wy, 126, 184 + wy, 120, 177 + wy, COLOR_PAPER);
    g.drawLine(114, 184 + wy, 120, 177 + wy, COLOR_BLACK);
    g.drawLine(126, 184 + wy, 120, 177 + wy, COLOR_BLACK);

    g.setTextColor(COLOR_BLACK);
    g.setTextSize(2);
    if (len <= 17) {
        int tx = max(14, (LCD_WIDTH - len * 12) / 2);
        g.setCursor(tx, 193 + wy);
        g.print(pet.statusMsg);
        return;
    }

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

    g.setCursor(tx1, 186 + wy);
    g.print(line1);
    g.setCursor(tx2, 203 + wy);
    g.print(line2);
}

void drawGameHeader(lgfx::LGFX_Sprite &g, uint16_t color, const char *text) {
    // Scuffed hand-drawn text + wobbly underline directly on fur background
    int len = (int)strlen(text);
    g.setTextSize(2);
    g.setTextColor(color);
    g.setCursor(13, 7);
    g.print(text);
    g.setTextColor(COLOR_BLACK);
    g.setCursor(12, 6);
    g.print(text);
    g.drawLine(12, 24 + uiWig, min(228, 12 + len * 12), 25 - uiWig, COLOR_BLACK);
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

static const int MAX_PARTICLES = 18;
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

void spawnBurst(float x, float y, uint16_t color, int count, uint8_t shape, float maxSpeed = 3.0f, float spread = 24.0f) {
    int actualCount = max(1, count / 2);
    int sp = max(1, (int)spread);
    for (int i = 0; i < actualCount; i++) {
        float ox = (float)random(-sp, sp + 1);
        float oy = (float)random(-(sp * 3) / 4, (sp * 3) / 4 + 1);
        float angle = ((float)random(360)) * (3.14159f / 180.0f);
        float speed = 0.8f + ((float)random(100) / 100.0f) * maxSpeed;
        float vx = cosf(angle) * speed;
        float vy = sinf(angle) * speed - 0.7f; // slight upward lift
        uint8_t life = 14 + random(12);
        uint8_t size = 2 + random(3);
        spawnParticle(x + ox, y + oy, vx, vy, color, size, life, shape);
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
            case 1: { // Bubble droplet / ring - fast single circle
                int r = p.size * 2;
                g.drawCircle(px, py, r, p.color);
                break;
            }
            case 2: { // Fast pixel-art heart (fillRect only — zero lag)
                g.fillRect(px - 5, py - 4, 4, 4, p.color);
                g.fillRect(px + 1, py - 4, 4, 4, p.color);
                g.fillRect(px - 6, py - 2, 12, 4, p.color);
                g.fillRect(px - 4, py + 2, 8, 2, p.color);
                g.fillRect(px - 2, py + 4, 4, 2, p.color);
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

void drawSpriteTrans(lgfx::LGFX_Sprite &g, int dstX, int dstY, int w, int h, const uint16_t *data, uint16_t transKey) {
    g.pushImage(dstX, dstY, w, h, data, transKey);
}

void drawButterflyWithPattern(lgfx::LGFX_Sprite &g, int dstX, int dstY,
                              uint16_t col1, uint16_t col2) {
    // Replace BUTTERFLY_WING_MASK (red greenscreen) with a random 2-color wing pattern
    uint16_t buf[BUG_SPRITE_W * BUG_SPRITE_H];
    for (int y = 0; y < BUG_SPRITE_H; y++) {
        for (int x = 0; x < BUG_SPRITE_W; x++) {
            uint16_t px = pgm_read_word(&bug_butterfly_sprite[y * BUG_SPRITE_W + x]);
            if (px == BUTTERFLY_WING_MASK) {
                bool stripe = (((x / 3) + (y / 3)) & 1) != 0;
                px = stripe ? col1 : col2;
            }
            buf[y * BUG_SPRITE_W + x] = px;
        }
    }
    g.pushImage(dstX, dstY, BUG_SPRITE_W, BUG_SPRITE_H, buf, (uint16_t)COLOR_BUG_BG);
}

void drawHatOnHead(lgfx::LGFX_Sprite &g, int baseX, int baseY, float angleDeg) {
    if (equippedHat <= 0 || pet.isSleeping) return;
    static const uint16_t hatCols[4] = {COLOR_RED, COLOR_ENERGY, COLOR_GREEN, COLOR_CLEAN};
    uint16_t col = hatCols[constrain(equippedHat - 1, 0, 3)];
    float pivX = baseX + 120.0f;
    float pivY = baseY + 76.0f;
    float dx = 0.0f;
    float dy = -48.0f;
    float rad = angleDeg * 0.01745329f;
    int hx = (int)roundf(pivX + dx * cosf(rad) - dy * sinf(rad));
    int hy = (int)roundf(pivY + dx * sinf(rad) + dy * cosf(rad));
    g.fillCircle(hx, hy, 14, col);
    g.drawCircle(hx, hy, 14, COLOR_BLACK);
    g.fillCircle(hx - 4, hy - 4, 3, COLOR_WHITE);
}

void drawProp(lgfx::LGFX_Sprite &g, unsigned long now) {
    if (prop.kind == 0) return;
    int px = (int)prop.x;
    int py = (int)prop.y;
    if (prop.kind == 1) {
        // Yarn ball rolling on the floor
        g.fillCircle(px, py, 12, prop.col1);
        g.drawCircle(px, py, 12, COLOR_BLACK);
        g.drawLine(px - 8, py - 4, px + 8, py + 4, COLOR_BLACK);
        g.drawLine(px - 6, py + 6, px + 6, py - 6, COLOR_BLACK);
        g.drawLine(px + 9, py + 7, px + 18 + uiWig * 2, py + 10, prop.col1);
    } else if (prop.kind == 2) {
        drawButterflyWithPattern(g, px - BUG_SPRITE_W / 2, py - BUG_SPRITE_H / 2 - uiWig * 2, prop.col1, prop.col2);
    } else if (prop.kind == 3) {
        drawSpriteTrans(g, px - BUG_SPRITE_W / 2, py - BUG_SPRITE_H / 2 - uiWig * 2, BUG_SPRITE_W, BUG_SPRITE_H, bug_fly_sprite, COLOR_BUG_BG);
    }
}

void drawFishScaled2x(lgfx::LGFX_Sprite &g, int dstX, int dstY, int fishIdx, bool silhouette = false) {
    const uint16_t *fs = (const uint16_t *)pgm_read_ptr(&fish_sprites[constrain(fishIdx, 0, NUM_FISH_TYPES - 1)]);
    for (int y = 0; y < FISH_SPRITE_H; y++) {
        for (int x = 0; x < FISH_SPRITE_W; x++) {
            uint16_t c = pgm_read_word(&fs[y * FISH_SPRITE_W + x]);
            if (c == COLOR_FISH_BG) continue;
            g.fillRect(dstX + x * 2, dstY + y * 2, 2, 2, silhouette ? COLOR_BLACK : c);
        }
    }
}

void drawCompositePart(lgfx::LGFX_Sprite &g, int baseX, int baseY, int partX, int partY,
                       int w, int h, const uint16_t *data, float angleDeg, float scale = 1.0f) {
    if (fabsf(angleDeg) < 0.8f && fabsf(scale - 1.0f) < 0.05f) {
        drawSpriteTrans(g, baseX + partX, baseY + partY, w, h, data, FACE_TRANS);
        return;
    }
    float pivX = baseX + 120.0f;
    float pivY = baseY + 76.0f;
    float dx = ((baseX + partX + w * 0.5f) - pivX) * scale;
    float dy = ((baseY + partY + h * 0.5f) - pivY) * scale;
    float rad = angleDeg * 0.01745329f;
    float cs = cosf(rad), sn = sinf(rad);
    float cx = pivX + dx * cs - dy * sn;
    float cy = pivY + dx * sn + dy * cs;
    g.pushImageRotateZoom(cx, cy, w * 0.5f, h * 0.5f, angleDeg, scale, scale, w, h, data, (uint16_t)FACE_TRANS);
}

void drawCompositeFace(lgfx::LGFX_Sprite &g, int baseX, int baseY, FacePartId eyesId, FacePartId mouthId, unsigned long now, float angleDeg = 0.0f, float scale = 1.0f) {
    int frame = (now / 220) % 2;
    drawCompositePart(g, baseX, baseY, EYE_X, EYE_Y, EYE_W, EYE_H, face_eyes[eyesId][frame], angleDeg, scale);
    drawCompositePart(g, baseX, baseY, MOUTH_X, MOUTH_Y, MOUTH_W, MOUTH_H, face_mouths[mouthId][frame], angleDeg, scale);
}

void drawPetCompositeOrGif(lgfx::LGFX_Sprite &g, unsigned long now) {
    // Only use full-body GIF when sleeping; all awake expressions use instant RAM composite faces
    if (pet.isSleeping) {
        gifLayer.draw(petDrawX, petDrawY);
        return;
    }
    FacePartId eyes = FACE_IDLE;
    FacePartId mouth = FACE_IDLE;
    if (now < pet.overrideEndTime) {
        if (pet.overrideEmotion == EMOTION_SQUINT) {
            eyes = FACE_SQUINT;
            mouth = FACE_HAPPY;
        } else if (pet.overrideEmotion == EMOTION_EATING) {
            eyes = FACE_HAPPY;
            mouth = FACE_HUNGRY;
        } else {
            eyes = FACE_HAPPY;
            mouth = FACE_HAPPY;
        }
        drawCompositeFace(g, petDrawX, petDrawY, eyes, mouth, now, petDrawAngle);
        drawHatOnHead(g, petDrawX, petDrawY, petDrawAngle);
        return;
    }
    // Modular Eyes + Mouth mixing based on combined stats!
    if (pet.energy < 30) eyes = FACE_SLEEPY;
    else if (pet.happiness >= 85) eyes = FACE_HAPPY;
    else if (pet.cleanliness < 35) eyes = FACE_SQUINT;

    if (pet.hunger < 35) mouth = FACE_HUNGRY;
    else if (pet.cleanliness < 35) mouth = FACE_DIRTY;
    else if (pet.happiness >= 80) mouth = FACE_HAPPY;

    if (now < microUntil) {
        eyes = microEyes;
        mouth = microMouth;
    }

    drawCompositeFace(g, petDrawX, petDrawY, eyes, mouth, now, petDrawAngle);
    drawHatOnHead(g, petDrawX, petDrawY, petDrawAngle);
}

void render(unsigned long now) {
    lcd.waitDMA();               // wait for previous frame's DMA before overwriting scenePixels
    uiWig = (now / 220) % 2;
    scene.fillScreen(COLOR_PET_BG);

    switch (mode) {
        case MODE_PET:
            drawStatusBar(scene);
            drawPetCompositeOrGif(scene, now);
            drawProp(scene, now);
            drawSpeechBubble(scene, now);
            drawFooter(scene);
            break;

        case MODE_GAME_FEED: {
            drawGameHeader(scene, COLOR_HUNGER, "SNACK RUSH!");
            scene.setTextColor(COLOR_BLACK);
            scene.setTextSize(1);
            scene.setCursor(14, 30);
            scene.printf("PTS:%d  %d/10", feed.score, feed.spawned);
            if (feed.combo >= 2) {
                scene.setTextColor(COLOR_ENERGY);
                scene.setCursor(164, 30 + uiWig);
                scene.printf("COMBO x%d!", feed.combo);
            }
            FacePartId feedEyes = FACE_HUNGRY;
            FacePartId feedMouth = FACE_HUNGRY;
            if (now < pet.overrideEndTime) {
                if (pet.overrideEmotion == EMOTION_SQUINT) {
                    feedEyes = FACE_SQUINT;
                    feedMouth = FACE_DIRTY;
                } else {
                    feedEyes = FACE_HAPPY;
                    feedMouth = FACE_HAPPY;
                }
            }
            drawCompositeFace(scene, petDrawX, petDrawY, feedEyes, feedMouth, now, petDrawAngle);
            if (feed.active) {
                if (feed.isHazard) {
                    drawSpriteTrans(scene, feed.x - PEPPER_W / 2, feed.y - PEPPER_H / 2,
                                    PEPPER_W, PEPPER_H, pepper_sprite, GAME_SPRITE_TRANS);
                } else {
                    if (feed.isGolden) {
                        int pulse = 24 + ((now / 70) % 4);
                        scene.drawCircle(feed.x, feed.y, pulse, COLOR_ENERGY);
                        scene.drawCircle(feed.x, feed.y, pulse - 2, COLOR_WHITE);
                    }
                    drawTreat(scene);
                }
            }
            static const char *fLabels[4] = {"L1", "L2", "L3", "L4"};
            static const uint16_t fColors[4] = {0, 0, 0, 0};
            drawFooterButtons(scene, fLabels, fColors);
            break;
        }

        case MODE_GAME_WASH: {
            drawGameHeader(scene, COLOR_CLEAN, wash.phase == 0 ? "SHAKE & SCRUB!" : "TILT TO RINSE!");
            // Scuffed hand-drawn progress bar
            int barW = (int)(180.0f * (wash.foam / 100.0f));
            if (barW > 0) {
                scene.fillRect(30, 31, max(3, barW), 9, wash.phase == 0 ? COLOR_SOAP : COLOR_CLEAN);
            }
            scene.drawRect(30, 30, 180, 11, COLOR_BLACK);

            if (wash.phase == 0) {
                drawCompositeFace(scene, petDrawX, petDrawY, FACE_SQUINT, FACE_DIRTY, now, petDrawAngle);
            } else {
                drawCompositeFace(scene, petDrawX, petDrawY, FACE_HAPPY, FACE_HAPPY, now, petDrawAngle);
            }

            // Draw soap foam puffs on Kekusis (fast single fillCircle per puff)
            for (int i = 0; i < 8; i++) {
                if (!wash.puffs[i].active) continue;
                scene.fillCircle(wash.puffs[i].x, wash.puffs[i].y, wash.puffs[i].r, COLOR_WHITE);
            }

            // Phase 1: Showerhead & falling water stream
            if (wash.phase == 1 && wash.finishAt == 0) {
                int sx = (int)wash.showerX;
                drawSpriteTrans(scene, sx - SHOWER_W / 2, 42, SHOWER_W, SHOWER_H, shower_sprite, GAME_SPRITE_TRANS);
                for (int dx = -12; dx <= 12; dx += 6) {
                    int wy = 74 + ((now / 18 + abs(dx) * 3) % 14);
                    for (int y = wy; y < 190; y += 16) {
                        scene.drawFastVLine(sx + dx, y, 8, COLOR_CLEAN);
                    }
                }
                static const char *fLabels[4] = {"LEFT", "RIGHT", "---", "BACK"};
                static const uint16_t fColors[4] = {0, 0, 0, 0};
                drawFooterButtons(scene, fLabels, fColors);
            } else if (wash.phase == 0) {
                int soapX = 98 + (int)(sinf(now * 0.01f) * 26.0f);
                int soapY = 172 + (int)(cosf(now * 0.014f) * 6.0f);
                drawSpriteTrans(scene, soapX, soapY, SOAP_W, SOAP_H, soap_sprite, GAME_SPRITE_TRANS);
                scene.setTextColor(COLOR_BLACK);
                scene.setTextSize(1);
                scene.setCursor(44, 210);
                scene.print("SHAKE OR MASH [1-3]!");
                static const char *fLabels[4] = {"SCRUB", "SCRUB", "SCRUB", "BACK"};
                static const uint16_t fColors[4] = {0, 0, 0, 0};
                drawFooterButtons(scene, fLabels, fColors);
            }
            break;
        }

        case MODE_GAME_PLAY: {
            drawGameHeader(scene, COLOR_HAPPY, "PATTERN MEMORY!");
            FacePartId feedEyes = FACE_HUNGRY;
            FacePartId feedMouth = FACE_HUNGRY;
            if (now < pet.overrideEndTime) {
                if (pet.overrideEmotion == EMOTION_SQUINT) {
                    feedEyes = FACE_SQUINT;
                    feedMouth = FACE_DIRTY;
                } else {
                    feedEyes = FACE_HAPPY;
                    feedMouth = FACE_HAPPY;
                }
            }
            drawCompositeFace(scene, petDrawX, petDrawY, feedEyes, feedMouth, now, petDrawAngle);
            // 4 Simon-Says scuffed doodle pads at bottom (Y: 170..210)
            static const uint16_t padCols[4] = {COLOR_RED, COLOR_ENERGY, COLOR_GREEN, COLOR_CLEAN};
            for (int i = 0; i < 4; i++) {
                int px = 14 + i * 54;
                bool lit = (play.activePad == i);
                drawWiggleRect(scene, px, 170 - (lit ? uiWig : 0), 48, 40, lit ? COLOR_PAPER : padCols[i], COLOR_BLACK);
                scene.setTextColor((lit || i == 1) ? COLOR_BLACK : COLOR_WHITE);
                scene.setTextSize(2);
                scene.setCursor(px + 18, 182 - (lit ? uiWig : 0));
                scene.print(i + 1);
            }
            scene.setTextColor(COLOR_BLACK);
            scene.setTextSize(1);
            scene.setCursor(14, 30);
            scene.printf("LVL %d  %s", play.seqLen - 2, play.showing ? "WATCH!" : "YOUR TURN!");
            break;
        }

        case MODE_GAME_WINE: {
            drawGameHeader(scene, COLOR_HAPPY, "WINE DATE!");
            // Draw Kekusis on the left side using fast composite face
            drawCompositeFace(scene, -40, PET_GIF_Y,
                              wine.roundDone ? (wine.resultColor == COLOR_RED ? FACE_SQUINT : FACE_HAPPY) : FACE_IDLE,
                              wine.roundDone ? (wine.resultColor == COLOR_RED ? FACE_DIRTY : FACE_HAPPY) : (wine.pouring ? FACE_HUNGRY : FACE_IDLE),
                              now, petDrawAngle);

            // Hand-drawn wine glass at (130, 62), size 90x115
            int glassX = 130, glassY = 62;
            int gx = glassX + WINE_GLASS_W / 2;
            int bowlTopY = glassY + WINE_BOWL_TOP;
            int bowlBotY = glassY + WINE_BOWL_BOT;
            int bowlH = bowlBotY - bowlTopY;

            // 2D Cellular Fluid Simulation rendering (horizontal span-batched)
            for (int sy = 0; sy < WineState::SIM_H; sy++) {
                int py = bowlTopY + sy * 2;
                int runStart = -1;
                uint16_t runCol = 0;
                for (int sx = 0; sx <= WineState::SIM_W; sx++) {
                    bool isWine = (sx < WineState::SIM_W && wine.grid[sy][sx] == 1);
                    uint16_t c = 0;
                    if (isWine) {
                        bool topAir = (sy == 0 || wine.grid[sy - 1][sx] == 0);
                        c = topAir ? 0xF810 : (sy > WineState::SIM_H * 2 / 3 ? 0x6002 : 0x9004);
                    }
                    if (isWine && runStart < 0) {
                        runStart = sx;
                        runCol = c;
                    } else if ((!isWine || c != runCol) && runStart >= 0) {
                        scene.fillRect(glassX + runStart * 2, py, (sx - runStart) * 2, 2, runCol);
                        runStart = isWine ? sx : -1;
                        runCol = c;
                    }
                }
            }

            // Pouring stream when pouring
            if (wine.pouring && !wine.roundDone) {
                scene.fillRect(gx - 2, 46, 4, max(4, bowlTopY - 46), 0xB806);
            }

            // Hand-drawn wine glass outline
            drawSpriteTrans(scene, glassX, glassY, WINE_GLASS_W, WINE_GLASS_H, wine_glass_sprite, WINE_GLASS_TRANS);

            // Target line
            int targetY = bowlBotY - (int)((wine.targetLevel / 100.0f) * bowlH);
            for (int dx = -38; dx <= 38; dx += 8) {
                scene.drawFastHLine(gx + dx, targetY, 5, COLOR_ENERGY);
            }
            scene.fillTriangle(gx - 44, targetY - 4, gx - 44, targetY + 4, gx - 36, targetY, COLOR_ENERGY);

            // Round & result banner
            scene.setTextColor(COLOR_BLACK);
            scene.setTextSize(1);
            scene.setCursor(14, 30);
            scene.printf("ROUND %d/3", 4 - wine.roundsLeft);

            if (wine.roundDone) {
                drawWiggleRect(scene, 14, 172, 118, 28, COLOR_PAPER, COLOR_BLACK);
                scene.setTextColor(wine.resultColor == COLOR_ENERGY ? COLOR_BLACK : wine.resultColor);
                scene.setTextSize(2);
                scene.setCursor(22, 178 - uiWig);
                scene.print(wine.resultMsg);
            }

            static const char *fLabels[4] = {"POUR", "---", "---", "BACK"};
            static const uint16_t fColors[4] = {0, 0, 0, 0};
            drawFooterButtons(scene, fLabels, fColors);
            break;
        }

        case MODE_GAME_BUGS: {
            drawGameHeader(scene, COLOR_GREEN, "WHACK-A-BUG!");
            unsigned long elapsed = (now >= bugs.startAt) ? (now - bugs.startAt) : 0;
            int secLeft = max(0, 20 - (int)(elapsed / 1000));
            scene.setTextColor(COLOR_BLACK);
            scene.setTextSize(1);
            scene.setCursor(14, 30);
            scene.printf("PTS:%d   %2ds", bugs.score, secLeft);

            // 4 simple squished gray holes staggered left-to-right matching buttons [1, 2, 3, 4]:
            // [1]=top-left, [2]=bot-left, [3]=top-right, [4]=bot-right
            static const int cx[4] = {46, 86, 154, 194};
            static const int cy[4] = {104, 178, 104, 178};
            for (int i = 0; i < 4; i++) {
                bool bonked = (now < bugs.slots[i].bonkUntil);
                int oy = bonked ? 2 : 0;
                scene.fillEllipse(cx[i], cy[i] + oy, 38, 15, 0x7BEF);
                scene.fillEllipse(cx[i], cy[i] + 2 + oy, 28, 9, 0x5ACB);

                if (bugs.slots[i].active) {
                    float pop = min(1.0f, (float)(now - bugs.slots[i].spawnAt) / 140.0f);
                    int by = cy[i] - (int)(pop * 22.0f) - uiWig;
                    uint8_t kind = bugs.slots[i].kind;
                    if (kind == 2) {
                        // Spiky Bomb
                        scene.fillCircle(cx[i], by, 13, COLOR_RED);
                        scene.drawCircle(cx[i], by, 13, COLOR_BLACK);
                        scene.fillTriangle(cx[i] - 15, by, cx[i] - 10, by - 5, cx[i] - 10, by + 5, COLOR_BLACK);
                        scene.fillTriangle(cx[i] + 15, by, cx[i] + 10, by - 5, cx[i] + 10, by + 5, COLOR_BLACK);
                        scene.fillRect(cx[i] - 5, by - 4, 3, 4, COLOR_WHITE);
                        scene.fillRect(cx[i] + 2, by - 4, 3, 4, COLOR_WHITE);
                    } else if (kind == 1) {
                        // Butterfly with random wing color pattern!
                        drawButterflyWithPattern(scene, cx[i] - BUG_SPRITE_W / 2, by - BUG_SPRITE_H / 2,
                                                 bugs.slots[i].wingCol1, bugs.slots[i].wingCol2);
                    } else {
                        // Hand-drawn fly sprite
                        drawSpriteTrans(scene, cx[i] - BUG_SPRITE_W / 2, by - BUG_SPRITE_H / 2,
                                        BUG_SPRITE_W, BUG_SPRITE_H, bug_fly_sprite, COLOR_BUG_BG);
                    }
                }
            }
            static const char *fLabels[4] = {"B1", "B2", "B3", "B4"};
            static const uint16_t fColors[4] = {0, 0, 0, 0};
            drawFooterButtons(scene, fLabels, fColors);
            break;
        }

        case MODE_GAME_MAZE: {
            drawGameHeader(scene, COLOR_CLEAN, "TILT LABYRINTH");
            unsigned long elapsed = (now >= maze.startAt) ? (now - maze.startAt) : 0;
            int secLeft = max(0, 60 - (int)(elapsed / 1000));
            scene.setTextColor(COLOR_BLACK);
            scene.setTextSize(1);
            scene.setCursor(14, 30);
            scene.printf("LV %d/3   TIME:%2ds", maze.level + 1, secLeft);

            // Sketchbook maze board (16, 50) size 208x160 directly on paper
            scene.fillRect(16, 50, 208, 160, COLOR_PAPER);
            for (int r = 0; r < 10; r++) {
                for (int c = 0; c < 13; c++) {
                    uint8_t t = maze.grid[r][c];
                    int tx = 16 + c * 16;
                    int ty = 50 + r * 16;
                    if (t == 1) {
                        scene.fillRect(tx, ty, 16, 16, 0x4A69);
                        scene.drawRect(tx, ty, 16, 16, COLOR_BLACK);
                    } else if (t == 2) {
                        scene.fillCircle(tx + 8, ty + 8, 6, COLOR_RED);
                        scene.fillCircle(tx + 8, ty + 8, 3, COLOR_BLACK);
                    } else if (t == 3) {
                        scene.fillRoundRect(tx + 2, ty + 2, 12, 12, 3, uiWig ? COLOR_ENERGY : COLOR_GREEN);
                        scene.drawRoundRect(tx + 2, ty + 2, 12, 12, 3, COLOR_BLACK);
                        scene.fillCircle(tx + 8, ty + 8, 2, COLOR_BLACK);
                    }
                }
            }
            // Rolling Kekusis ball
            int ballX = 16 + (int)maze.bx;
            int ballY = 50 + (int)maze.by;
            uint16_t ballCol = (now < maze.hurtUntil) ? COLOR_RED : COLOR_ENERGY;
            scene.fillCircle(ballX, ballY, 5, ballCol);
            scene.drawCircle(ballX, ballY, 5, COLOR_BLACK);
            scene.drawPixel(ballX - 2, ballY - 1, COLOR_BLACK);
            scene.drawPixel(ballX + 2, ballY - 1, COLOR_BLACK);

            static const char *fLabels[4] = {"DOWN", "---", "---", "BACK"};
            static const uint16_t fColors[4] = {0, 0, 0, 0};
            drawFooterButtons(scene, fLabels, fColors);
            break;
        }

        case MODE_GAME_FISHING: {
            drawGameHeader(scene, COLOR_CLEAN, "FISHING!");
            scene.setTextColor(COLOR_BLACK);
            scene.setTextSize(1);
            scene.setCursor(14, 30);
            scene.printf("PTS:%d  CASTS:%d", fish.score, fish.castsLeft);

            // Bigger pond water on the right side
            scene.fillEllipse(164, 174, 72, 34, COLOR_CLEAN);
            scene.drawEllipse(164, 174, 72, 34, COLOR_BLACK);
            scene.drawLine(126, 170 + uiWig, 166, 170 + uiWig, COLOR_WHITE);
            scene.drawLine(152, 184 - uiWig, 192, 184 - uiWig, COLOR_WHITE);

            // Smaller Kekusis on the left bank
            FacePartId fEyes = (fish.phase == 2) ? FACE_SQUINT : (fish.phase == 4 ? FACE_HAPPY : FACE_IDLE);
            FacePartId fMouth = (fish.phase == 2) ? FACE_HUNGRY : (fish.phase == 4 ? FACE_HAPPY : FACE_IDLE);
            drawCompositeFace(scene, -76, PET_GIF_Y + 26, fEyes, fMouth, now, petDrawAngle, 0.65f);

            // Bigger fishing rod (56x72) with exact pixel tip coordinates
            int rodX = 58, rodY = 92;
            bool bent = (fish.phase == 2 || fish.phase == 3);
            drawSpriteTrans(scene, rodX, rodY, ROD_SPRITE_W, ROD_SPRITE_H,
                            bent ? rod_bent_sprite : rod_idle_sprite, COLOR_FISH_BG);
            int tipX = rodX + (bent ? ROD_BENT_TIP_X : ROD_IDLE_TIP_X);
            int tipY = rodY + (bent ? ROD_BENT_TIP_Y : ROD_IDLE_TIP_Y);

            if (fish.phase >= 1 && fish.phase <= 3) {
                int bobX = 166 + (fish.phase == 3 ? (uiWig ? 4 : -4) : 0);
                int bobY = 172 + (fish.phase == 2 ? 5 : uiWig * 2);
                scene.drawLine(tipX, tipY, bobX, bobY, COLOR_BLACK);
                // Crisp pixel-art red/white floater bobber
                scene.fillCircle(bobX, bobY, 6, COLOR_RED);
                scene.fillRect(bobX - 5, bobY, 11, 5, COLOR_WHITE);
                scene.drawCircle(bobX, bobY, 6, COLOR_BLACK);
                if (fish.phase == 2) {
                    scene.setTextColor(COLOR_RED);
                    scene.setTextSize(3);
                    scene.setCursor(160, 128 - uiWig * 2);
                    scene.print("!");
                }
            }

            if (fish.phase == 3) {
                scene.setTextColor(COLOR_BLACK);
                scene.setTextSize(1);
                scene.setCursor(14, 46);
                scene.print("REEL");
                scene.fillRect(44, 46, (int)(fish.progress * 1.1f), 7, COLOR_GREEN);
                scene.drawRect(44, 46, 110, 7, COLOR_BLACK);

                scene.setCursor(14, 58);
                scene.print("TENS");
                uint16_t tCol = (fish.tension > 75.0f) ? COLOR_RED : COLOR_ENERGY;
                scene.fillRect(44, 58, (int)(fish.tension * 1.1f), 7, tCol);
                scene.drawRect(44, 58, 110, 7, COLOR_BLACK);
            } else if (fish.phase == 4) {
                // Bigger 2x crisp fish (64x64, no anti-aliasing)
                drawFishScaled2x(scene, 134, 106 - uiWig * 2, fish.fishType, false);
            }

            if (fish.msg[0] != '\0') {
                scene.setTextColor(COLOR_BLACK);
                scene.setTextSize(2);
                scene.setCursor(12, 198);
                scene.print(fish.msg);
            }

            const char *fAct = (fish.phase == 0) ? "CAST" : (fish.phase == 2 ? "HOOK!" : (fish.phase == 3 ? "REEL" : "WAIT"));
            const char *f2 = (fish.phase == 0) ? "FISH" : "---";
            const char *fLabels[4] = {fAct, f2, "---", "BACK"};
            static const uint16_t fColors[4] = {0, 0, 0, 0};
            drawFooterButtons(scene, fLabels, fColors);
            break;
        }

        case MODE_MENU_FISHDEX: {
            drawGameHeader(scene, COLOR_CLEAN, "FISHDEX");
            bool unlocked = ((fishMask & (1UL << fishdexIdx)) != 0);
            int unlockedCount = 0;
            for (int i = 0; i < NUM_FISH_TYPES; i++) {
                if (fishMask & (1UL << i)) unlockedCount++;
            }
            scene.setTextColor(COLOR_BLACK);
            scene.setTextSize(1);
            scene.setCursor(14, 30);
            scene.printf("FISH %d/%d  (FOUND: %d/%d)", fishdexIdx + 1, NUM_FISH_TYPES, unlockedCount, NUM_FISH_TYPES);

            // Crisp 2x sprite (or pure black silhouette if locked!)
            drawFishScaled2x(scene, 88, 52 - uiWig, fishdexIdx, !unlocked);

            const FishInfo &fi = FISH_CATALOG[fishdexIdx];
            scene.setTextColor(COLOR_BLACK);
            scene.setTextSize(2);
            const char *dispName = unlocked ? fi.name : "???";
            scene.setCursor(max(12, (LCD_WIDTH - (int)strlen(dispName) * 12) / 2), 126);
            scene.print(dispName);

            scene.setTextSize(1);
            if (unlocked) {
                scene.setTextColor(fi.rarityCol == COLOR_ENERGY ? COLOR_BLACK : fi.rarityCol);
                scene.setCursor(max(12, (LCD_WIDTH - (int)strlen(fi.rarity) * 6) / 2), 152);
                scene.print(fi.rarity);
                scene.setTextColor(COLOR_BLACK);
                scene.setCursor(max(12, (LCD_WIDTH - (int)strlen(fi.desc) * 6) / 2), 172);
                scene.print(fi.desc);
            } else {
                scene.setTextColor(0x4A69);
                scene.setCursor(108, 152);
                scene.print("???");
                scene.setCursor(60, 172);
                scene.print("Catch me in Fishing!");
            }

            static const char *fLabels[4] = {"PREV", "NEXT", "---", "BACK"};
            static const uint16_t fColors[4] = {0, 0, 0, 0};
            drawFooterButtons(scene, fLabels, fColors);
            break;
        }

        case MODE_MENU_GAMES: {
            drawGameHeader(scene, COLOR_HAPPY, "GAMES");
            static const char *gameNames[5] = {"PATTERN MEMORY", "WINE DATE", "WHACK-A-BUG!", "TILT LABYRINTH", "FISHING"};
            for (int i = 0; i < 5; i++) {
                int ry = 36 + i * 36;
                bool sel = (i == gamesMenuIdx);
                if (sel) drawWiggleRect(scene, 14, ry, 212, 30, COLOR_PAPER, COLOR_BLACK);
                scene.setTextColor(COLOR_BLACK);
                scene.setTextSize(2);
                scene.setCursor(24, ry + 7 - (sel ? uiWig : 0));
                scene.printf("%s%s", sel ? "> " : "  ", gameNames[i]);
            }
            static const char *fLabels[4] = {"UP", "DOWN", "PLAY", "BACK"};
            static const uint16_t fColors[4] = {COLOR_CLEAN, COLOR_CLEAN, COLOR_HAPPY, COLOR_RED};
            drawFooterButtons(scene, fLabels, fColors);
            break;
        }

        case MODE_MENU_CARE: {
            drawGameHeader(scene, COLOR_HUNGER, "CARE");
            const char *sleepOpt = pet.isSleeping ? "WAKE UP" : "SLEEP";
            static const char *hatNames[5] = {"NONE", "RED", "YEL", "GRN", "BLU"};
            char hatLabel[16];
            snprintf(hatLabel, sizeof(hatLabel), "HAT:%s", hatNames[constrain(equippedHat, 0, 4)]);
            const char *careNames[4] = {"FEED", "WASH", sleepOpt, hatLabel};
            char statBadges[4][12];
            snprintf(statBadges[0], 12, "H:%d%%", pet.hunger);
            snprintf(statBadges[1], 12, "C:%d%%", pet.cleanliness);
            snprintf(statBadges[2], 12, "E:%d%%", pet.energy);
            statBadges[3][0] = '\0';
            for (int i = 0; i < 4; i++) {
                int ry = 42 + i * 42;
                bool sel = (i == careMenuIdx);
                if (sel) drawWiggleRect(scene, 16, ry, 208, 34, COLOR_PAPER, COLOR_BLACK);
                scene.setTextColor(COLOR_BLACK);
                scene.setTextSize(2);
                scene.setCursor(26, ry + 9 - (sel ? uiWig : 0));
                scene.printf("%s%s", sel ? "> " : "  ", careNames[i]);
                if (statBadges[i][0]) {
                    scene.setTextSize(1);
                    scene.setCursor(176, ry + 13 - (sel ? uiWig : 0));
                    scene.print(statBadges[i]);
                }
            }
            static const char *fLabels[4] = {"UP", "DOWN", "OK", "BACK"};
            static const uint16_t fColors[4] = {COLOR_CLEAN, COLOR_CLEAN, COLOR_HUNGER, COLOR_RED};
            drawFooterButtons(scene, fLabels, fColors);
            break;
        }

        case MODE_MENU_SETTINGS: {
            drawGameHeader(scene, COLOR_CLEAN, "SETTINGS");
            int vol = buzzer.getVolume();
            scene.setTextColor(COLOR_BLACK);
            scene.setTextSize(2);
            scene.setCursor(36, 74);
            scene.print("BUZZER VOLUME");

            scene.setTextColor(vol == 0 ? COLOR_RED : COLOR_BLACK);
            scene.setCursor(vol == 0 ? 88 : 98, 102);
            if (vol == 0) scene.print("MUTED");
            else scene.printf("%d%%", vol);

            // Scuffed hand-drawn volume slider
            int barX = 32, barY = 136, barW = 176, barH = 12;
            int fillW = (barW * vol) / 100;
            if (fillW > 0) scene.fillRect(barX + 1, barY + 1, max(3, fillW - 2), barH - 2, COLOR_CLEAN);
            scene.drawRect(barX, barY, barW, barH, COLOR_BLACK);
            int knobX = constrain(barX + fillW, barX + 6, barX + barW - 6);
            scene.fillCircle(knobX, barY + barH / 2 - uiWig, 7, COLOR_ENERGY);
            scene.drawCircle(knobX, barY + barH / 2 - uiWig, 7, COLOR_BLACK);

            static const char *fLabels[4] = {"VOL+", "VOL-", "TEST", "BACK"};
            static const uint16_t fColors[4] = {COLOR_ENERGY, COLOR_HUNGER, COLOR_HAPPY, COLOR_RED};
            drawFooterButtons(scene, fLabels, fColors);
            break;
        }
    }

    // Dynamic particles & effects rendered smoothly over scene
    updateAndDrawParticles(scene);

    // One atomic update: the panel never sees a partially composed frame.
    // DMA runs asynchronously while loop() handles inputs & physics!
    scene.pushSprite(0, 0);
}

// ==========================================
// Minigame state machines (no blocking delays)
// ==========================================
void returnToPetMode(PetEmotion emotion, const char *message,
                     unsigned long messageMs, unsigned long overrideMs) {
    mode = MODE_PET;
    inputUnlockAt = millis() + 900;
    petTargetX = PET_GIF_X;
    petTargetY = PET_GIF_Y;
    pet.triggerEmotionOverride(emotion, overrideMs);
    pet.setStatus(message, messageMs);
    savePetState();
}

void startFeedGame() {
    mode = MODE_GAME_FEED;
    feed.lane = 1;
    feed.x = laneX[feed.lane];
    feed.y = 44;
    feed.spawned = 0;
    feed.score = 0;
    feed.combo = 0;
    feed.active = false;
    feed.isGolden = false;
    feed.isHazard = false;
    feed.nextSpawnAt = millis() + 250;
    feed.lastMoveAt = millis();
    feed.finishAt = 0;
    petTargetX = laneX[feed.lane] - PET_GIF_W / 2;
    petTargetY = 88;
    petFloatX = petTargetX;
    petFloatY = petTargetY;

    Serial.println("\n>>> MINIGAME: SNACK RUSH STARTED <<<");
    Serial.println("Catch treats (gold = 2x!), dodge red X hazards! [1-4]");
}

void updateFeedGame(unsigned long now) {
    if (feed.finishAt != 0 && now >= feed.finishAt) {
        bool success = feed.score >= 5;
        char summary[32];
        snprintf(summary, sizeof(summary), "Scored %d pts! Yum!", feed.score);
        returnToPetMode(success ? EMOTION_HAPPY : EMOTION_IDLE,
                        summary, 3000, 3500);
        return;
    }

    if (!feed.active && feed.spawned < 10 && now >= feed.nextSpawnAt) {
        feed.active = true;
        int offset = 1 + random(3);
        feed.lane = (feed.lane < 0) ? random(4) : (feed.lane + offset) % 4;
        feed.x = laneX[feed.lane];
        feed.y = 44;
        feed.type = random(NUM_TREAT_TYPES);
        int roll = random(10);
        feed.isHazard = (feed.spawned >= 2 && roll < 2);
        feed.isGolden = (!feed.isHazard && roll >= 8);
        feed.speed = 2 + (feed.spawned / 5);
        feed.spawned++;
        feed.lastMoveAt = now;
    }

    if (!feed.active && feed.spawned >= 10 && feed.finishAt == 0) {
        feed.finishAt = now + 400;
    }

    if (!feed.active) return;

    unsigned long dt = now - feed.lastMoveAt;
    feed.lastMoveAt = now;
    if (dt > 50) dt = 50;
    int previousY = feed.y;
    feed.y += (feed.speed * (int)dt) / 22;

    bool crossedCatchBand = previousY <= 165 && feed.y >= 135;
    if (crossedCatchBand && feed.lane == petDrawLane()) {
        feed.active = false;
        feed.nextSpawnAt = now + 380;
        if (feed.isHazard) {
            feed.combo = 0;
            pet.triggerEmotionOverride(EMOTION_SQUINT, 500);
            triggerPetTween(-14.0f, 5.0f, 12.0f, 420);
            buzzer.play(SND_WASH_WRONG);
            spawnBurst(feed.x, 145, COLOR_RED, 10, 0, 2.8f);
        } else {
            feed.combo++;
            int pts = (feed.isGolden ? 2 : 1) + (feed.combo >= 3 ? 1 : 0);
            feed.score += pts;
            pet.hunger = min(HUNGER_MAX, pet.hunger + (feed.isGolden ? 16 : 10));
            pet.happiness = min(HAPPINESS_MAX, pet.happiness + 5 + min(6, feed.combo));
            pet.triggerEmotionOverride(EMOTION_EATING, 450);
            triggerPetTween(feed.isGolden ? 10.0f : 5.0f, -6.0f, feed.isGolden ? 9.0f : 4.0f, 300);
            buzzer.play(feed.isGolden ? SND_MATCH_WIN : SND_FEED_CATCH);
            spawnBurst(feed.x, 145, feed.isGolden ? COLOR_ENERGY : COLOR_HAPPY, 10, 0, 3.0f);
            if (feed.isGolden) spawnBurst(feed.x, 138, 0xFBB8, 6, 2, 2.0f);
        }
    } else if (feed.y > 180) {
        feed.active = false;
        feed.nextSpawnAt = now + 380;
        if (feed.isHazard) {
            // Successfully dodged!
            feed.score++;
            buzzer.play(SND_WASH_POP);
        } else {
            feed.combo = 0;
            buzzer.play(SND_WASH_WRONG);
            spawnBurst(feed.x, 175, COLOR_RED, 6, 0, 1.8f);
        }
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
}

void startWashGame() {
    mode = MODE_GAME_WASH;
    wash.phase = 0;
    wash.foam = 0.0f;
    wash.showerX = 120.0f;
    wash.showerTargetX = 120.0f;
    wash.score = 0;
    wash.lastUpdateAt = millis();
    wash.lastScrubAt = 0;
    wash.finishAt = 0;
    for (int i = 0; i < 8; i++) {
        wash.puffs[i].x = 45 + random(150);
        wash.puffs[i].y = 75 + random(95);
        wash.puffs[i].r = 8 + random(5);
        wash.puffs[i].active = false;
    }
    petTargetX = PET_GIF_X;
    petTargetY = PET_GIF_Y;

    Serial.println("\n>>> MINIGAME: TUB & RINSE STARTED <<<");
    Serial.println("Phase 1: Shake ESP32 or mash [1-3] to build foam!");
}

void handleWashInput(int button);

void updateWashGame(unsigned long now) {
    unsigned long dt = now - wash.lastUpdateAt;
    wash.lastUpdateAt = now;
    if (dt > 50) dt = 50;
    float dtSec = dt / 1000.0f;

    if (wash.finishAt != 0 && now >= wash.finishAt) {
        pet.cleanliness = min(CLEANLINESS_MAX, pet.cleanliness + 50);
        pet.happiness = min(HAPPINESS_MAX, pet.happiness + 20);
        returnToPetMode(EMOTION_WASHING, "Squeaky clean!", 3500, 4000);
        return;
    }

    if (wash.phase == 0) {
        // Shake-to-scrub using onboard IMU!
        if (shakeDetector.isReady() && shakeDetector.lastDelta() > 0.28f && (now - wash.lastScrubAt >= 110)) {
            wash.lastScrubAt = now;
            handleWashInput(0);
        }
    } else if (wash.phase == 1 && wash.finishAt == 0) {
        // Tilt or hold [1]/[2] to move showerhead smoothly
        if (shakeDetector.isReady()) {
            float tilt = shakeDetector.lastAx();
            if (fabsf(tilt) > 0.10f) {
                wash.showerTargetX = constrain(wash.showerTargetX + tilt * 240.0f * dtSec, 26.0f, 214.0f);
            }
        }
        if (digitalRead(buttons[0].pin) == LOW) wash.showerTargetX = max(26.0f, wash.showerTargetX - 240.0f * dtSec);
        if (digitalRead(buttons[1].pin) == LOW) wash.showerTargetX = min(214.0f, wash.showerTargetX + 240.0f * dtSec);
        wash.showerX += (wash.showerTargetX - wash.showerX) * 0.40f;

        // Rinse away foam puffs under the showerhead
        int activeCount = 0;
        for (int i = 0; i < 8; i++) {
            if (!wash.puffs[i].active) continue;
            activeCount++;
            if (abs((int)wash.showerX - wash.puffs[i].x) < 26) {
                wash.puffs[i].active = false;
                wash.score++;
                activeCount--;
                buzzer.play(SND_WASH_POP);
                spawnBurst(wash.puffs[i].x, wash.puffs[i].y, COLOR_CLEAN, 2, 1, 2.2f);
            }
        }
        wash.foam = (100.0f * activeCount) / 8.0f;
        if (activeCount == 0) {
            wash.finishAt = now + 400;
            triggerPetTween(0.0f, -8.0f, 10.0f, 400);
            buzzer.play(SND_MATCH_WIN);
            spawnBurst(120, 115, COLOR_ENERGY, 12, 0, 3.2f);
        }
    }
}

void handleWashInput(int button) {
    if (button == 3) {
        returnToPetMode(EMOTION_IDLE, "Bath paused!", 1500, 0);
        return;
    }
    if (wash.finishAt != 0) return;

    if (wash.phase == 0) {
        wash.foam = min(100.0f, wash.foam + 12.5f);
        int targetActive = (int)((wash.foam / 100.0f) * 8.0f);
        for (int i = 0; i < targetActive; i++) {
            if (!wash.puffs[i].active) {
                wash.puffs[i].active = true;
                spawnBurst(wash.puffs[i].x, wash.puffs[i].y, COLOR_SOAP, 2, 1, 2.0f);
            }
        }
        triggerPetTween((random(2) ? 6.0f : -6.0f), -2.0f, 5.0f, 180);
        buzzer.play(SND_WASH_POP);
        if (wash.foam >= 100.0f) {
            wash.phase = 1;
            triggerPetTween(0.0f, -6.0f, 8.0f, 300);
            buzzer.play(SND_FEED_CATCH);
            Serial.println("-> FOAMY! Now tilt ESP32 or use [1]/[2] to rinse!");
        }
    } else if (wash.phase == 1) {
        if (button == 0 && digitalRead(buttons[0].pin) == HIGH) wash.showerTargetX = max(26.0f, wash.showerTargetX - 28.0f);
        else if (button == 1 && digitalRead(buttons[1].pin) == HIGH) wash.showerTargetX = min(214.0f, wash.showerTargetX + 28.0f);
    }
}

void startPlayGame() {
    mode = MODE_GAME_PLAY;
    play.seqLen = 3;
    play.score = 0;
    play.showIdx = 0;
    play.inputIdx = 0;
    play.activePad = -1;
    play.showing = true;
    play.roundDone = false;
    play.stepAt = millis() + 450;
    play.padOffAt = 0;
    play.nextRoundAt = 0;
    for (int i = 0; i < PlayState::MAX_SEQ; i++) play.seq[i] = random(4);
    petTargetX = PET_GIF_X;
    petTargetY = PET_GIF_Y;
    Serial.println("\n>>> MINIGAME: PATTERN MEMORY STARTED <<<");
}

void updatePlayGame(unsigned long now) {
    if (play.activePad >= 0 && now >= play.padOffAt) {
        play.activePad = -1;
    }
    if (play.roundDone) {
        if (now >= play.nextRoundAt) {
            play.roundDone = false;
            if (play.seqLen > PlayState::MAX_SEQ || play.inputIdx < 0) {
                char summary[32];
                snprintf(summary, sizeof(summary), "Pattern Lv.%d!", play.score);
                returnToPetMode(play.score >= 2 ? EMOTION_HAPPY : EMOTION_IDLE, summary, 3500, 4000);
                return;
            }
            play.showIdx = 0;
            play.inputIdx = 0;
            play.showing = true;
            play.stepAt = now + 450;
        }
        return;
    }
    if (play.showing && now >= play.stepAt) {
        if (play.showIdx < play.seqLen) {
            int pad = play.seq[play.showIdx];
            play.activePad = pad;
            play.padOffAt = now + 280;
            play.stepAt = now + 420;
            play.showIdx++;
            triggerPetTween((pad - 1.5f) * 4.5f, -2.0f, 0.0f, 0);
            buzzer.play(SND_BTN);
        } else {
            play.showing = false;
            play.inputIdx = 0;
        }
    }
}

void handlePlayInput(int button) {
    if (play.showing || play.roundDone) return;
    if (button < 0 || button > 3) return;

    play.activePad = button;
    play.padOffAt = millis() + 200;

    if (button == play.seq[play.inputIdx]) {
        buzzer.play(SND_BTN);
        spawnBurst(38 + button * 54, 185, COLOR_ENERGY, 6, 0, 2.5f);
        play.inputIdx++;
        if (play.inputIdx >= play.seqLen) {
            play.score++;
            pet.happiness = min(HAPPINESS_MAX, pet.happiness + 10);
            play.seqLen++;
            play.roundDone = true;
            play.nextRoundAt = millis() + 900;
            triggerPetTween(0.0f, -8.0f, 10.0f, 500);
            buzzer.play(SND_MATCH_WIN);
            spawnBurst(120, 110, COLOR_HAPPY, 8, 2, 3.2f);
        }
    } else {
        play.inputIdx = -1;
        play.roundDone = true;
        play.nextRoundAt = millis() + 900;
        triggerPetTween(-12.0f, 4.0f, 14.0f, 450);
        buzzer.play(SND_MATCH_MISS);
        spawnBurst(38 + button * 54, 185, COLOR_RED, 8, 0, 2.5f);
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
    wine.hasPoured = false;
    wine.settling = false;
    wine.roundDone = false;
    wine.lastUpdateAt = millis();
    wine.settleUntil = 0;
    wine.nextRoundAt = 0;
    wine.totalHappiness = 0;
    wine.resultMsg[0] = '\0';
    wine.resultColor = COLOR_WHITE;
    initWineGrid();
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
    wine.hasPoured = false;
    wine.settling = false;
    wine.roundDone = false;
    wine.lastUpdateAt = millis();
    initWineGrid();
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
            triggerPetTween(8.0f, -6.0f, 10.0f, 500);
            buzzer.play(SND_MATCH_WIN);
            spawnBurst(175, 110, COLOR_HAPPY, 12, 2, 3.0f);
        } else if (diff <= 10.0f) {
            gain = 10;
            strncpy(wine.resultMsg, "GREAT!", sizeof(wine.resultMsg));
            wine.resultColor = COLOR_ENERGY;
            triggerPetTween(5.0f, -4.0f, 6.0f, 350);
            buzzer.play(SND_FEED_CATCH);
            spawnBurst(175, 110, COLOR_ENERGY, 10, 0, 2.8f);
        } else if (diff <= 20.0f) {
            gain = 5;
            strncpy(wine.resultMsg, "OKAY!", sizeof(wine.resultMsg));
            wine.resultColor = COLOR_CLEAN;
            triggerPetTween(-4.0f, 0.0f, 4.0f, 250);
            buzzer.play(SND_WASH_POP);
        } else {
            gain = 1;
            strncpy(wine.resultMsg, wine.fillLevel > wine.targetLevel ? "TOO FULL!" : "TOO LOW!", sizeof(wine.resultMsg));
            wine.resultColor = COLOR_RED;
            triggerPetTween(-12.0f, 3.0f, 14.0f, 450);
            buzzer.play(SND_MATCH_MISS);
            spawnBurst(175, 110, COLOR_RED, 8, 0, 2.2f);
        }
        pet.happiness = min(HAPPINESS_MAX, pet.happiness + gain);
        wine.totalHappiness += gain;
        return;
    }
    // Hold [1] to POUR, release [1] to SERVE!
    bool btn1Held = (!wine.settling && digitalRead(buttons[0].pin) == LOW);
    if (btn1Held) {
        wine.pouring = true;
        wine.hasPoured = true;
    } else if (wine.hasPoured && !wine.settling) {
        wine.pouring = false;
        wine.settling = true;
        wine.settleUntil = now + 600;
        buzzer.play(SND_BTN);
        return;
    }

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

    // Button 1: hold on hardware (handled in updateWineGame), or click-toggle in PC Controller
    if (button == 0) {
        if (digitalRead(buttons[0].pin) == LOW) return; // physical hold handled by updateWineGame
        if (!wine.pouring) {
            wine.pouring = true;
        } else {
            wine.pouring = false;
            wine.settling = true;
            wine.settleUntil = millis() + 600;
            buzzer.play(SND_BTN);
        }
    }
}

void startBugGame() {
    mode = MODE_GAME_BUGS;
    bugs.score = 0;
    bugs.combo = 0;
    bugs.startAt = millis();
    bugs.nextSpawnAt = millis() + 250;
    for (int i = 0; i < 4; i++) {
        bugs.slots[i].active = false;
        bugs.slots[i].bonkUntil = 0;
    }
    Serial.println("\n>>> MINIGAME: WHACK-A-BUG! STARTED <<<");
}

void updateBugGame(unsigned long now) {
    if (now < bugs.startAt) return;
    unsigned long elapsed = now - bugs.startAt;
    if (elapsed >= 20000) {
        int happyGain = min(30, 8 + max(0, bugs.score) / 10);
        pet.happiness = min(HAPPINESS_MAX, pet.happiness + happyGain);
        savePetState();
        char summary[32];
        snprintf(summary, sizeof(summary), "Bugs: %d pts!", bugs.score);
        returnToPetMode(bugs.score >= 80 ? EMOTION_HAPPY : EMOTION_IDLE, summary, 3500, 4000);
        return;
    }

    int activeCount = 0;
    for (int i = 0; i < 4; i++) {
        if (bugs.slots[i].active) {
            if (now >= bugs.slots[i].hideAt) {
                if (bugs.slots[i].kind != 2) bugs.combo = 0;
                bugs.slots[i].active = false;
            } else {
                activeCount++;
            }
        }
    }

    int maxAtOnce = (elapsed > 10000) ? 2 : 1;
    if (now >= bugs.nextSpawnAt && activeCount < maxAtOnce) {
        int freeIdx[4];
        int freeCount = 0;
        for (int i = 0; i < 4; i++) {
            if (!bugs.slots[i].active) freeIdx[freeCount++] = i;
        }
        if (freeCount > 0) {
            int slot = freeIdx[random(freeCount)];
            int r = random(10);
            bugs.slots[slot].active = true;
            bugs.slots[slot].kind = (r == 0) ? 2 : (r <= 2 ? 1 : 0); // 10% bomb, 20% butterfly, 70% fly
            static const uint16_t wingPal[6] = {COLOR_ENERGY, COLOR_HAPPY, COLOR_CLEAN, COLOR_GREEN, COLOR_SOAP_HI, COLOR_HUNGER};
            int c1 = random(6);
            int c2 = (c1 + 1 + random(5)) % 6;
            bugs.slots[slot].wingCol1 = wingPal[c1];
            bugs.slots[slot].wingCol2 = wingPal[c2];
            bugs.slots[slot].spawnAt = now;
            unsigned long stayMs = (unsigned long)max(1150L, 1750L - (long)(elapsed / 35));
            bugs.slots[slot].hideAt = now + stayMs;
            bugs.nextSpawnAt = now + (unsigned long)max(550L, 850L - (long)(elapsed / 65));
        }
    }
}

void handleBugInput(int button) {
    if (button < 0 || button > 3) return;
    unsigned long now = millis();
    static const int bx[4] = {46, 86, 154, 194};
    static const int by[4] = {88, 162, 88, 162};
    bugs.slots[button].bonkUntil = now + 140;

    if (!bugs.slots[button].active) {
        bugs.combo = 0;
        buzzer.play(SND_BTN);
        return;
    }

    uint8_t kind = bugs.slots[button].kind;
    bugs.slots[button].active = false;
    if (kind == 2) {
        bugs.score = max(0, bugs.score - 15);
        bugs.combo = 0;
        buzzer.play(SND_WASH_WRONG);
        spawnBurst(bx[button], by[button], COLOR_RED, 8, 0, 2.8f);
    } else {
        bugs.combo++;
        int pts = (kind == 1 ? 25 : 10) + (bugs.combo >= 3 ? 5 : 0);
        bugs.score += pts;
        buzzer.play(kind == 1 ? SND_MATCH_WIN : SND_FEED_CATCH);
        spawnBurst(bx[button], by[button], kind == 1 ? COLOR_ENERGY : COLOR_GREEN, 8, kind == 1 ? 2 : 0, 2.8f);
    }
}

void resetMazeBall() {
    maze.vx = 0.0f;
    maze.vy = 0.0f;
    maze.bx = 24.0f;
    maze.by = 24.0f;
    for (int r = 0; r < 10; r++) {
        for (int c = 0; c < 13; c++) {
            if (maze.grid[r][c] == 4) {
                maze.bx = c * 16.0f + 8.0f;
                maze.by = r * 16.0f + 8.0f;
                return;
            }
        }
    }
}

void generateMazeLevel(int lvl) {
    maze.level = constrain(lvl, 0, 2);
    for (int r = 0; r < 10; r++) {
        for (int c = 0; c < 13; c++) maze.grid[r][c] = 1;
    }

    // Randomized DFS backtracker on 6x4 rooms: c in {1,3,5,7,9,11}, r in {1,3,5,7}
    uint8_t stackR[24], stackC[24];
    int sp = 0;
    int sr = 7, sc = 1; // start at bottom-left so floating UP is natural
    maze.grid[sr][sc] = 4;
    stackR[sp] = sr;
    stackC[sp] = sc;
    sp++;

    int goalR = 1, goalC = 11, maxDepth = 0;
    while (sp > 0) {
        int cr = stackR[sp - 1];
        int cc = stackC[sp - 1];
        if (sp > maxDepth) {
            maxDepth = sp;
            goalR = cr;
            goalC = cc;
        }
        int dirs[4][2] = {{0, 2}, {0, -2}, {2, 0}, {-2, 0}};
        int valid[4];
        int vCount = 0;
        for (int d = 0; d < 4; d++) {
            int nr = cr + dirs[d][0];
            int nc = cc + dirs[d][1];
            if (nr >= 1 && nr <= 7 && nc >= 1 && nc <= 11 && maze.grid[nr][nc] == 1) {
                valid[vCount++] = d;
            }
        }
        if (vCount > 0) {
            int d = valid[random(vCount)];
            int nr = cr + dirs[d][0];
            int nc = cc + dirs[d][1];
            maze.grid[cr + dirs[d][0] / 2][cc + dirs[d][1] / 2] = 0;
            maze.grid[nr][nc] = 0;
            stackR[sp] = nr;
            stackC[sp] = nc;
            sp++;
        } else {
            sp--;
        }
    }

    maze.grid[goalR][goalC] = 3;

    // Optional dead-end hazard pits on levels 2 & 3 (never block the main path)
    int pitsLeft = lvl;
    for (int r = 1; r <= 7 && pitsLeft > 0; r += 2) {
        for (int c = 1; c <= 11 && pitsLeft > 0; c += 2) {
            if (maze.grid[r][c] != 0) continue;
            int openNeighbors = (maze.grid[r - 1][c] == 0) + (maze.grid[r + 1][c] == 0) +
                                (maze.grid[r][c - 1] == 0) + (maze.grid[r][c + 1] == 0);
            if (openNeighbors == 1 && random(3) == 0) {
                maze.grid[r][c] = 2;
                pitsLeft--;
            }
        }
    }

    resetMazeBall();
}

bool mazeHitsWall(float x, float y) {
    static const float rad = 4.2f;
    int minC = max(0, (int)((x - rad) / 16.0f));
    int maxC = min(12, (int)((x + rad) / 16.0f));
    int minR = max(0, (int)((y - rad) / 16.0f));
    int maxR = min(9, (int)((y + rad) / 16.0f));
    for (int r = minR; r <= maxR; r++) {
        for (int c = minC; c <= maxC; c++) {
            if (maze.grid[r][c] == 1) return true;
        }
    }
    return false;
}

void startMazeGame() {
    mode = MODE_GAME_MAZE;
    maze.score = 0;
    maze.startAt = millis();
    maze.lastUpdateAt = millis();
    maze.hurtUntil = 0;
    maze.zeroAx = shakeDetector.isReady() ? shakeDetector.lastAx() : 0.0f;
    maze.zeroAy = shakeDetector.isReady() ? shakeDetector.lastAy() : 0.0f;
    maze.filtTx = 0.0f;
    maze.filtTy = 0.0f;
    generateMazeLevel(0);
    Serial.println("\n>>> MINIGAME: TILT LABYRINTH STARTED <<<");
}

void updateMazeGame(unsigned long now) {
    if (now < maze.startAt) return;
    unsigned long elapsed = now - maze.startAt;
    if (elapsed >= 60000) {
        int happyGain = min(28, 8 + maze.score * 6);
        pet.happiness = min(HAPPINESS_MAX, pet.happiness + happyGain);
        savePetState();
        char summary[32];
        snprintf(summary, sizeof(summary), "Maze: %d/3 cleared!", maze.score);
        returnToPetMode(maze.score >= 2 ? EMOTION_HAPPY : EMOTION_IDLE, summary, 3500, 4000);
        return;
    }

    unsigned long dt = (now >= maze.lastUpdateAt) ? (now - maze.lastUpdateAt) : 0;
    maze.lastUpdateAt = now;
    if (dt > 50) dt = 50;
    float dtSec = dt / 1000.0f;

    // Always floats UP automatically; hold [1] to go DOWN. Tilt left/right to steer X.
    float targetVx = 0.0f;
    float targetVy = (digitalRead(buttons[0].pin) == LOW) ? 115.0f : -115.0f;
    if (shakeDetector.isReady()) {
        float rawTx = shakeDetector.lastAx() - maze.zeroAx;
        maze.filtTx += (rawTx - maze.filtTx) * 0.35f;
        if (fabsf(maze.filtTx) > 0.08f) {
            float tx = maze.filtTx - copysignf(0.08f, maze.filtTx);
            targetVx = tx * 380.0f;
        }
    }

    targetVx = constrain(targetVx, -175.0f, 175.0f);
    maze.vx += (targetVx - maze.vx) * 0.24f;
    maze.vy += (targetVy - maze.vy) * 0.26f;

    float nx = maze.bx + maze.vx * dtSec;
    if (!mazeHitsWall(nx, maze.by)) maze.bx = nx;
    else maze.vx = -maze.vx * 0.30f;

    float ny = maze.by + maze.vy * dtSec;
    if (!mazeHitsWall(maze.bx, ny)) maze.by = ny;
    else maze.vy = -maze.vy * 0.30f;

    int c = constrain((int)(maze.bx / 16.0f), 0, 12);
    int r = constrain((int)(maze.by / 16.0f), 0, 9);
    uint8_t tile = maze.grid[r][c];
    if (tile == 2) {
        maze.hurtUntil = now + 400;
        buzzer.play(SND_WASH_WRONG);
        spawnBurst(16 + maze.bx, 50 + maze.by, COLOR_RED, 6, 0, 2.5f);
        resetMazeBall();
    } else if (tile == 3) {
        maze.score++;
        buzzer.play(SND_MATCH_WIN);
        spawnBurst(16 + maze.bx, 50 + maze.by, COLOR_ENERGY, 10, 2, 3.0f);
        if (maze.level >= 2) {
            int bonus = max(0, (int)((60000 - elapsed) / 1000));
            pet.happiness = min(HAPPINESS_MAX, pet.happiness + 28);
            savePetState();
            char summary[32];
            snprintf(summary, sizeof(summary), "All Mazes! +%ds!", bonus);
            returnToPetMode(EMOTION_HAPPY, summary, 3500, 4000);
        } else {
            generateMazeLevel(maze.level + 1);
        }
    }
}

void handleMazeInput(int button) {
    if (button == 3) {
        returnToPetMode(EMOTION_IDLE, "Maze paused!", 1500, 0);
        return;
    }
    // [1] hold goes DOWN (handled in updateMazeGame); [2] and [3] have no function
}

int pickWeightedFish() {
    uint32_t totalW = 0;
    uint16_t w[NUM_FISH_TYPES];
    for (int i = 0; i < NUM_FISH_TYPES; i++) {
        uint16_t base = FISH_CATALOG[i].weight;
        // Boost undiscovered fish by 2.2x
        if ((fishMask & (1UL << i)) == 0) base = (uint16_t)((base * 11) / 5);
        w[i] = base;
        totalW += base;
    }
    uint32_t r = (uint32_t)random((long)totalW);
    uint32_t acc = 0;
    for (int i = 0; i < NUM_FISH_TYPES; i++) {
        acc += w[i];
        if (r < acc) return i;
    }
    return 0;
}

void startFishingGame() {
    mode = MODE_GAME_FISHING;
    fish.phase = 0;
    fish.castsLeft = 3;
    fish.score = 0;
    fish.fishType = 0;
    fish.tension = 20.0f;
    fish.progress = 0.0f;
    fish.phaseUntil = 0;
    fish.lastUpdateAt = millis();
    strncpy(fish.msg, "Press [1] to CAST!", sizeof(fish.msg));
    Serial.println("\n>>> MINIGAME: FISHING STARTED <<<");
}

void updateFishingGame(unsigned long now) {
    unsigned long dt = (now >= fish.lastUpdateAt) ? (now - fish.lastUpdateAt) : 0;
    fish.lastUpdateAt = now;
    if (dt > 50) dt = 50;
    float dtSec = dt / 1000.0f;

    if (fish.phase == 1 && now >= fish.phaseUntil) {
        fish.phase = 2; // BITE!
        fish.phaseUntil = now + 1350;
        strncpy(fish.msg, "BITE! Press [1]!", sizeof(fish.msg));
        triggerPetTween(-8.0f, -4.0f, 10.0f, 400);
        buzzer.play(SND_ALERT);
        spawnBurst(172, 174, COLOR_CLEAN, 8, 1, 2.5f, 14.0f);
    } else if (fish.phase == 2 && now >= fish.phaseUntil) {
        buzzer.play(SND_MATCH_MISS);
        fish.castsLeft--;
        if (fish.castsLeft <= 0) {
            int happyGain = min(28, 6 + fish.score / 5);
            pet.happiness = min(HAPPINESS_MAX, pet.happiness + happyGain);
            char summary[32];
            snprintf(summary, sizeof(summary), "Fished: %d pts!", fish.score);
            returnToPetMode(fish.score >= 30 ? EMOTION_HAPPY : EMOTION_IDLE, summary, 3500, 4000);
        } else {
            fish.phase = 0;
            strncpy(fish.msg, "It got away! [1]", sizeof(fish.msg));
        }
    } else if (fish.phase == 3) {
        bool holding = (digitalRead(buttons[0].pin) == LOW);
        if (holding) {
            fish.tension += 52.0f * dtSec;
            fish.progress += 44.0f * dtSec;
        } else {
            fish.tension = max(0.0f, fish.tension - 62.0f * dtSec);
            fish.progress = max(0.0f, fish.progress - 12.0f * dtSec);
        }
        if (fish.tension >= 100.0f) {
            buzzer.play(SND_MATCH_MISS);
            triggerPetTween(-14.0f, 4.0f, 14.0f, 450);
            fish.castsLeft--;
            if (fish.castsLeft <= 0) {
                char summary[32];
                snprintf(summary, sizeof(summary), "Fished: %d pts!", fish.score);
                returnToPetMode(fish.score >= 30 ? EMOTION_HAPPY : EMOTION_IDLE, summary, 3500, 4000);
            } else {
                fish.phase = 0;
                strncpy(fish.msg, "Line snapped! [1]", sizeof(fish.msg));
            }
        } else if (fish.progress >= 100.0f) {
            fish.phase = 4;
            fish.fishType = pickWeightedFish();
            bool isNew = ((fishMask & (1UL << fish.fishType)) == 0);
            fishMask |= (1UL << fish.fishType);
            int pts = FISH_CATALOG[fish.fishType].pts;
            fish.score += pts;
            fish.phaseUntil = now + 1700;
            snprintf(fish.msg, sizeof(fish.msg), "%s +%d!", isNew ? "NEW!" : FISH_CATALOG[fish.fishType].name, pts);
            savePetState();
            triggerPetTween(10.0f, -8.0f, 12.0f, 500);
            buzzer.play(SND_MATCH_WIN);
            spawnBurst(166, 136, COLOR_ENERGY, 12, 2, 3.0f);
        }
    } else if (fish.phase == 4 && now >= fish.phaseUntil) {
        fish.castsLeft--;
        if (fish.castsLeft <= 0) {
            int happyGain = min(30, 8 + fish.score / 5);
            pet.happiness = min(HAPPINESS_MAX, pet.happiness + happyGain);
            char summary[32];
            snprintf(summary, sizeof(summary), "Fished: %d pts!", fish.score);
            returnToPetMode(EMOTION_HAPPY, summary, 3500, 4000);
        } else {
            fish.phase = 0;
            strncpy(fish.msg, "Press [1] to CAST!", sizeof(fish.msg));
        }
    }
}

void handleFishingInput(int button) {
    if (button == 3) {
        returnToPetMode(EMOTION_IDLE, "Fishing paused!", 1500, 0);
        return;
    }
    if (button == 1 && fish.phase == 0) {
        buzzer.play(SND_BTN);
        fishdexIdx = 0;
        mode = MODE_MENU_FISHDEX;
        return;
    }
    if (button != 0) return;
    unsigned long now = millis();
    if (fish.phase == 0) {
        fish.phase = 1;
        fish.phaseUntil = now + 1200 + random(1800);
        strncpy(fish.msg, "Waiting for bite...", sizeof(fish.msg));
        buzzer.play(SND_WASH_POP);
        spawnBurst(172, 174, COLOR_CLEAN, 6, 1, 2.0f, 10.0f);
    } else if (fish.phase == 2) {
        fish.phase = 3;
        fish.tension = 22.0f;
        fish.progress = 15.0f;
        strncpy(fish.msg, "HOLD [1] to REEL!", sizeof(fish.msg));
        buzzer.play(SND_FEED_CATCH);
    } else if (fish.phase == 3) {
        // PC-controller single-click tap fallback
        fish.progress = min(100.0f, fish.progress + 18.0f);
        fish.tension = min(92.0f, fish.tension + 14.0f);
    }
}

// ==========================================
// Input handling
// ==========================================
void handleButtonPress(int button) {
    static unsigned long lastPress[4] = {0, 0, 0, 0};
    unsigned long now = millis();
    if (now < inputUnlockAt) return;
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
    if (mode == MODE_GAME_BUGS) {
        handleBugInput(button);
        return;
    }
    if (mode == MODE_GAME_MAZE) {
        handleMazeInput(button);
        return;
    }
    if (mode == MODE_GAME_FISHING) {
        handleFishingInput(button);
        return;
    }
    if (mode == MODE_MENU_FISHDEX) {
        buzzer.play(SND_BTN);
        if (button == 0) fishdexIdx = (fishdexIdx + NUM_FISH_TYPES - 1) % NUM_FISH_TYPES;
        else if (button == 1) fishdexIdx = (fishdexIdx + 1) % NUM_FISH_TYPES;
        else if (button == 3) mode = MODE_GAME_FISHING;
        return;
    }
    if (mode == MODE_MENU_GAMES) {
        buzzer.play(SND_BTN);
        if (button == 0) gamesMenuIdx = (gamesMenuIdx + 4) % 5;
        else if (button == 1) gamesMenuIdx = (gamesMenuIdx + 1) % 5;
        else if (button == 2) {
            if (pet.isSleeping) {
                mode = MODE_PET;
                pet.setStatus("Kekusis is asleep!", 2000);
            } else if (gamesMenuIdx == 1) {
                startWineGame();
            } else if (gamesMenuIdx == 2) {
                startBugGame();
            } else if (gamesMenuIdx == 3) {
                startMazeGame();
            } else if (gamesMenuIdx == 4) {
                startFishingGame();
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
        if (button == 0) careMenuIdx = (careMenuIdx + 3) % 4;
        else if (button == 1) careMenuIdx = (careMenuIdx + 1) % 4;
        else if (button == 2) {
            if (careMenuIdx == 0) {
                if (pet.isSleeping) { mode = MODE_PET; pet.setStatus("Kekusis is asleep!", 2000); }
                else startFeedGame();
            } else if (careMenuIdx == 1) {
                if (pet.isSleeping) { mode = MODE_PET; pet.setStatus("Don't splash water!", 2000); }
                else startWashGame();
            } else if (careMenuIdx == 2) {
                pet.isSleeping = !pet.isSleeping;
                pet.setStatus(pet.isSleeping ? "Goodnight! Zzz..." : "Good morning!",
                              pet.isSleeping ? 3000 : 2500);
                buzzer.play(pet.isSleeping ? SND_SLEEP : SND_WAKE);
                savePetState();
                mode = MODE_PET;
            } else {
                equippedHat = (equippedHat + 1) % 5;
                savePetState();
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
            if (pet.isSleeping) {
                pet.isSleeping = false;
                pet.setStatus("Good morning!", 2500);
                buzzer.play(SND_WAKE);
                savePetState();
            } else {
                static const char *sweetMsgs[4] = {
                    "*boop!* Teehee!",
                    "*purrs* Love u!",
                    "Wheee!! *wiggle*",
                    "U are the best!"
                };
                int pick = random(4);
                pet.happiness = min(HAPPINESS_MAX, pet.happiness + 3);
                PetEmotion emo = (pick == 0) ? EMOTION_SQUINT : (pick == 2 ? EMOTION_PLAYING : EMOTION_HAPPY);
                if (prop.kind == 1) {
                    prop.vx = -prop.vx * 1.4f;
                    prop.vy = -5.0f;
                    pet.setStatus("Bats the yarn!", 1800);
                    triggerPetTween(12.0f, -10.0f, 12.0f, 450, 0.025f);
                    buzzer.play(SND_WASH_POP);
                    spawnBurst(prop.x, prop.y, prop.col1, 8, 0, 2.5f, 16.0f);
                } else {
                    pet.triggerEmotionOverride(emo, 2200);
                    pet.setStatus(sweetMsgs[pick], 2200);
                    if (pick == 0) triggerPetTween(-15.0f, 6.0f, 10.0f, 450, 0.032f);
                    else if (pick == 1) triggerPetTween(9.0f, -3.0f, 5.0f, 500, 0.016f);
                    else if (pick == 2) triggerPetTween(14.0f, -14.0f, 16.0f, 650, 0.028f);
                    else triggerPetTween(-10.0f, -5.0f, 7.0f, 450, 0.020f);
                    buzzer.play(pick == 2 ? SND_FEED_CATCH : SND_PET);
                    spawnBurst(120, pick == 0 ? 125 : 105, pick == 2 ? COLOR_ENERGY : COLOR_SOAP_HI, 10, pick == 2 ? 0 : 2, 2.8f);
                }
                savePetState();
            }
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
                    pet.setStatus("Whoa! Everything's spinning!", 2200);
                    triggerPetTween(20.0f, -6.0f, 22.0f, 900, 0.035f);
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
    if (pet.isSleeping) gifLayer.open(EMOTION_SLEEPING);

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

    // Only react with full tilt/lean when actively shaking profusely (delta > 0.35g)
    bool shakingHard = (shakeDetector.isReady() && mode == MODE_PET && !pet.isSleeping && shakeDetector.lastDelta() > 0.35f);
    float imuTiltX = shakingHard ? shakeDetector.lastAx() : 0.0f;
    float imuTiltY = shakingHard ? shakeDetector.lastAy() : 0.0f;
    bool tilting = shakingHard;

    petFloatX += (petTargetX - petFloatX) * 0.32f;
    petFloatY += (petTargetY - petFloatY) * 0.32f;
    if (mode == MODE_GAME_FEED) {
        petTargetAngle = constrain((petTargetX - petFloatX) * 0.22f, -14.0f, 14.0f);
    } else if (mode == MODE_PET && !pet.isSleeping) {
        petTargetAngle = tilting
            ? constrain(imuTiltX * 28.0f, -24.0f, 24.0f)
            : sinf(now * 0.0022f) * 3.0f;
    } else {
        petTargetAngle = 0.0f;
    }
    petAngle += (petTargetAngle - petAngle) * 0.24f;
    float activeWobble = 0.0f;
    if (now < petWobbleUntil) {
        float fade = (float)(petWobbleUntil - now) / 600.0f;
        activeWobble = sinf(now * petWobbleFreq) * petWobbleAmp * min(1.0f, fade);
    }
    petDrawAngle = petAngle + activeWobble;
    int bobY = (mode == MODE_PET && !pet.isSleeping) ? (int)(sinf(now * 0.0045f) * 3.0f) : 0;
    petDrawX = (int)roundf(petFloatX);
    petDrawY = (int)roundf(petFloatY) + bobY;

    if (shakeDetector.update(now) && mode == MODE_PET) {
        if (pet.isSleeping) {
            buzzer.play(SND_ALERT);
            pet.setStatus("Zzz... stop shaking!", 2200);
            triggerPetTween(0.0f, 0.0f, 10.0f, 500, 0.030f);
        } else {
            pet.happiness = min(HAPPINESS_MAX, pet.happiness + 3);
            pet.triggerEmotionOverride(EMOTION_SQUINT, 2000);
            pet.setStatus("Whoa! Everything's spinning!", 2200);
            float dir = (shakeDetector.lastAx() >= 0.0f) ? 22.0f : -22.0f;
            triggerPetTween(dir, -6.0f, 22.0f, 950, 0.036f);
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
    } else if (mode == MODE_GAME_BUGS) {
        updateBugGame(now);
    } else if (mode == MODE_GAME_MAZE) {
        updateMazeGame(now);
    } else if (mode == MODE_GAME_FISHING) {
        updateFishingGame(now);
    } else {
        pet.update(now);
        if (pet.isSleeping && gifLayer.emotion() != EMOTION_SLEEPING) {
            gifLayer.open(EMOTION_SLEEPING);
        }
        // Expressive micro-actions, exact tilt reaction & idle wandering in MODE_PET
        if (mode == MODE_PET && !pet.isSleeping) {
            if (tilting) {
                petTargetX = PET_GIF_X + constrain((int)(imuTiltX * 32.0f), -26, 26);
                petTargetY = PET_GIF_Y + constrain((int)(imuTiltY * 14.0f), -12, 12);
                if (fabsf(imuTiltX) > 0.42f || fabsf(imuTiltY) > 0.42f) {
                    microEyes = FACE_SQUINT;
                    microMouth = FACE_HUNGRY;
                    microUntil = now + 180;
                }
            } else {
                petTargetY = PET_GIF_Y;
                if (now >= nextWanderAt) {
                    nextWanderAt = now + 3000 + random(3500);
                    petTargetX = PET_GIF_X + random(-10, 11);
                }
            }
            if (now >= nextMicroAt) {
                nextMicroAt = now + 3800 + random(4200);
                int r = random(5);
                if (r <= 1) {
                    microEyes = FACE_SQUINT; microMouth = FACE_IDLE; microUntil = now + 180; // quick blink
                } else if (r == 2) {
                    microEyes = FACE_SQUINT; microMouth = FACE_HAPPY; microUntil = now + 1400; // cute smirk
                    triggerPetTween(6.0f, -2.0f, 3.0f, 350, 0.015f);
                } else if (r == 3 && pet.energy < 60) {
                    microEyes = FACE_SLEEPY; microMouth = FACE_HUNGRY; microUntil = now + 1500;
                    pet.setStatus("*yaaaawn*", 1500);
                    triggerPetTween(-5.0f, 2.0f, 3.0f, 500, 0.010f); // sleepy mild yawn tilt
                } else {
                    microEyes = FACE_HAPPY; microMouth = FACE_HAPPY; microUntil = now + 1200;
                    triggerPetTween(7.0f, -4.0f, 5.0f, 400, 0.020f);
                }
            }
            // Random menu props (yarn ball, butterfly, fly)
            if (prop.kind == 0 && now >= prop.nextAt) {
                prop.kind = 1 + random(3); // 1=yarn, 2=butterfly, 3=fly
                prop.endAt = now + 7000;
                prop.nextAt = now + 15000 + random(12000);
                static const uint16_t pPal[5] = {COLOR_RED, COLOR_SOAP_HI, COLOR_ENERGY, COLOR_CLEAN, COLOR_GREEN};
                prop.col1 = pPal[random(5)];
                prop.col2 = pPal[random(5)];
                if (prop.kind == 1) {
                    prop.x = (random(2) == 0) ? 20.0f : 220.0f;
                    prop.y = 196.0f;
                    prop.vx = (prop.x < 120) ? 2.4f : -2.4f;
                    prop.vy = -3.0f;
                } else {
                    bool fromLeft = (random(2) == 0);
                    prop.x = fromLeft ? -16.0f : 256.0f;
                    prop.baseY = 68.0f + random(76);
                    prop.y = prop.baseY;
                    prop.vx = fromLeft ? 1.25f : -1.25f;
                    prop.vy = 0.0f;
                    prop.endAt = now + 9000;
                }
            } else if (prop.kind != 0) {
                if (now >= prop.endAt) {
                    prop.kind = 0;
                } else if (prop.kind == 1) {
                    prop.x += prop.vx;
                    prop.y += prop.vy;
                    prop.vy += 0.35f;
                    if (prop.y >= 198.0f) { prop.y = 198.0f; prop.vy = -fabsf(prop.vy) * 0.72f; }
                    if (prop.x < 18.0f || prop.x > 222.0f) prop.vx = -prop.vx;
                } else {
                    // Steady horizontal sine wave path across the screen
                    prop.x += prop.vx;
                    prop.y = prop.baseY + sinf(prop.x * 0.06f) * 16.0f;
                    if ((prop.vx > 0 && prop.x > 258.0f) || (prop.vx < 0 && prop.x < -18.0f)) {
                        prop.kind = 0;
                    }
                }
            }
        } else if (mode == MODE_PET && pet.isSleeping) {
            petTargetX = PET_GIF_X;
            prop.kind = 0;
        }
    }

    // Only decode GIF frames when sleeping
    if (mode == MODE_PET && pet.isSleeping) {
        gifLayer.update(now);
    }

    if (now - lastRenderAt >= FRAME_INTERVAL_MS) {
        lastRenderAt = now;
        render(now);
    }

    if (now - lastSaveAt >= SAVE_INTERVAL_MS) {
        lastSaveAt = now;
        savePetState();
    }
}
