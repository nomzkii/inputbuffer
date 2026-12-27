#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <map>
#include <string>
#include <thread>
#include <tuple>
#include <vector>

using namespace geode::prelude;

// ---------------------------------------------------------------- settings

static std::atomic<bool> s_enabled = true;
static std::atomic<bool> s_debug = true;
static std::atomic<int> s_ticks = 4;
static std::atomic<int> s_presses = 0, s_delayed = 0;

static constexpr int CHOICES[] { 1, 2, 4, 8, 16, 48 };

// ---------------------------------------------------------------- prediction
// BEGIN LOGIC
// Height above takeoff after each tick of a normal jump, measured from the
// game itself. One per (speed, size, gravity).
using ArcKey = std::tuple<float, float, bool>;
static std::map<ArcKey, std::vector<float>> s_arcs;

static float arcAt(std::vector<float> const& arc, int i) {
    int n = arc.size();
    if (i < n) return arc[i];
    // Past the measured part (falling further): keep applying gravity.
    float y = arc[n - 1], v = arc[n - 1] - arc[n - 2];
    float g = std::min(v - (arc[n - 2] - arc[n - 3]), 0.f);
    for (int k = n; k <= i; ++k) {
        v = std::max(v + g, -4.f);
        y += v;
    }
    return y;
}

struct Obstacle {
    CCRect rect;
    float radius; // > 0 for round hazards such as saws
    bool solid;
};

struct Body {
    float x, y, scale;
    float up; // 1 normal gravity, -1 flipped
};

static bool overlaps(Obstacle const& o, CCRect const& box) {
    if (o.radius <= 0.f) return o.rect.intersectsRect(box);
    float cx = o.rect.getMidX(), cy = o.rect.getMidY();
    float dx = cx - std::clamp(cx, box.getMinX(), box.getMaxX());
    float dy = cy - std::clamp(cy, box.getMinY(), box.getMaxY());
    return dx * dx + dy * dy < o.radius * o.radius;
}

// Would the cube live if it jumped after `delay` more ticks?
static bool survives(Body b, std::vector<float> const& arc,
    std::vector<Obstacle> const& obstacles, float dx, int delay) {
    float const size = 30.f * b.scale;
    float const half = size / 2;
    float x = b.x, lastY = b.y, landY = 0.f;
    int landedFor = -1;

    for (int k = 1; k <= delay + 400; ++k) {
        x += dx;
        int air = k - delay;
        float y = air <= 0 ? b.y : b.y + b.up * arcAt(arc, air);
        bool falling = (y - lastY) * b.up < 0.f;

        if (landedFor >= 0) {
            y = landY;
            if (++landedFor > 8) return true; // landed and still fine
        } else if (falling) {
            for (auto const& o : obstacles) {
                if (!o.solid || x + half < o.rect.getMinX() || x - half > o.rect.getMaxX()) continue;
                float top = b.up > 0 ? o.rect.getMaxY() : o.rect.getMinY();
                if ((lastY - b.up * half - top) * b.up >= -2.f && (y - b.up * half - top) * b.up <= 0.f) {
                    y = landY = top + b.up * half;
                    landedFor = 0;
                    break;
                }
            }
            // The level's floor is not an object.
            if (landedFor < 0 && b.up > 0 && y <= 105.f) {
                y = landY = 105.f;
                landedFor = 0;
            }
        }

        CCRect body(x - half, y - half, size, size);
        CCRect core(x - size * .15f, y - size * .15f, size * .3f, size * .3f);
        for (auto const& o : obstacles) {
            // Spikes kill on any touch; blocks only if they reach the middle.
            if (overlaps(o, o.solid ? core : body)) return false;
        }
        lastY = y;
    }
    return true;
}

// Ticks to delay a click: 0 = send now, -1 = dies and can't be saved.
static int bestDelay(Body b, std::vector<float> const& arc,
    std::vector<Obstacle> const& obstacles, float dx, int most) {
    if (survives(b, arc, obstacles, dx, 0)) return 0;
    for (int d = 1; d <= most; ++d) {
        if (survives(b, arc, obstacles, dx, d)) return d;
    }
    return -1;
}
// END LOGIC

#ifdef GEODE_IS_WINDOWS
static FILE* s_out = nullptr;

static void say(std::string const& text) {
    if (!s_out) return;
    std::fprintf(s_out, "%s\n", text.c_str());
    std::fflush(s_out);
}

static void showMenu() {
    say("\n===== INPUT BUFFER v4: jump predictor =====");
    say("Most ticks a deadly click may be delayed (cube only):");
    for (int i = 0; i < 6; ++i) {
        say(std::to_string(i + 1) + ". " + std::to_string(CHOICES[i]) + " tick"
            + (CHOICES[i] == 1 ? "" : "s")
            + (CHOICES[i] == s_ticks ? "   <-- selected" : ""));
    }
    say(std::string("t = on/off (now ") + (s_enabled ? "ON)" : "OFF)"));
    say(std::string("d = debug messages (now ") + (s_debug ? "ON)" : "OFF)"));
    say("s = status");
    say("Type a number or letter and press Enter.");
}

static void command(std::string const& line) {
    if (line.empty()) return showMenu();
    char c = line[0];
    if (line.size() == 1 && c >= '1' && c <= '6') {
        s_ticks = CHOICES[c - '1'];
    } else if (c == 't') {
        s_enabled = !s_enabled;
    } else if (c == 'd') {
        s_debug = !s_debug;
    } else if (c == 's') {
        say("clicks: " + std::to_string(s_presses) + ", delayed: " + std::to_string(s_delayed));
        return;
    } else {
        say("Unknown command.");
    }
    queueInMainThread([] {
        Mod::get()->setSavedValue("enabled", s_enabled.load());
        Mod::get()->setSavedValue("ticks", s_ticks.load());
        Mod::get()->setSavedValue("debug", s_debug.load());
    });
    showMenu();
}

static void openConsole() {
    AllocConsole(); // fails harmlessly if Geode's console is already open
    FILE* in = nullptr;
    fopen_s(&in, "CONIN$", "r");
    fopen_s(&s_out, "CONOUT$", "w");
    if (!in || !s_out) return;
    SetConsoleTitleA("Input Buffer");

    // Closing a console closes the game, so remove its X button. Also stop
    // a mouse click in the window from freezing output (and the game).
    DeleteMenu(GetSystemMenu(GetConsoleWindow(), FALSE), SC_CLOSE, MF_BYCOMMAND);
    HANDLE input = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    if (GetConsoleMode(input, &mode)) {
        SetConsoleMode(input, (mode | ENABLE_EXTENDED_FLAGS) & ~ENABLE_QUICK_EDIT_MODE);
    }

    showMenu();
    std::thread([in] {
        char line[64];
        while (std::fgets(line, sizeof(line), in)) {
            std::string text = line;
            while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
                text.pop_back();
            }
            command(text);
        }
    }).detach();
}
#else
static void say(std::string const& text) { log::info("{}", text); }
static void openConsole() {}
#endif

static void debug(std::string const& text) {
    if (s_debug) say(text);
}

$on_mod(Loaded) {
    s_enabled = Mod::get()->getSavedValue<bool>("enabled", true);
    s_debug = Mod::get()->getSavedValue<bool>("debug", true);
    int saved = Mod::get()->getSavedValue<int>("ticks", 4);
    for (int choice : CHOICES) {
        if (choice == saved) s_ticks = saved;
    }
    openConsole();
}

// ---------------------------------------------------------------- gameplay

static ArcKey keyFor(PlayerObject* p) {
    return { static_cast<float>(p->m_playerSpeed), p->m_vehicleSize, p->m_isUpsideDown };
}

static bool isCube(PlayerObject* p) {
    return !p->m_isShip && !p->m_isBird && !p->m_isDart && !p->m_isSwing
        && !p->m_isBall && !p->m_isRobot && !p->m_isSpider;
}

static std::vector<Obstacle> obstaclesNear(GJBaseGameLayer* gl, float from, float to) {
    std::vector<Obstacle> out;
    for (auto obj : CCArrayExt<GameObject*>(gl->m_objects)) {
        if (!obj || obj->m_isGroupDisabled || obj->m_isNoTouch) continue;
        auto type = obj->m_objectType;
        bool solid = type == GameObjectType::Solid;
        if (!solid && type != GameObjectType::Hazard
            && type != GameObjectType::AnimatedHazard) continue;
        float x = obj->getPositionX();
        if (x < from - 100.f || x > to + 100.f) continue;
        out.push_back({ obj->getObjectRect(), obj->m_objectRadius * obj->getScale(), solid });
    }
    return out;
}

// Only player 1 is handled.
struct State {
    bool down = false;    // is the real key/mouse held?
    int wait = 0;         // > 0 while a click is being delayed
    int held = 0;         // how long it was really held while delayed
    int release = 0;      // ticks until the matching release is sent
    int watch = 0;        // ticks until a delayed jump counts as a save
    bool wasGround = false;
    bool hasLast = false;
    float lastX = 0.f, lastY = 0.f, dx = 0.f;
    bool recording = false;
    float takeoff = 0.f;
    std::vector<float> arc;
    ArcKey key;
};

static State s;
static bool s_injecting = false; // true while the mod sends its own input

class $modify(SaverLayer, GJBaseGameLayer) {
    void inject(bool down) {
        s_injecting = true;
        this->handleButton(down, 1, true);
        s_injecting = false;
    }

    // How many ticks to delay this click. 0 = send it now.
    int chooseDelay() {
        auto p = m_player1;
        if (!isCube(p) || !p->m_isOnGround || s.dx < .1f) return 0;
        auto it = s_arcs.find(keyFor(p));
        if (it == s_arcs.end()) {
            debug("can't predict yet: make one normal jump first");
            return 0;
        }
        float x = p->getPositionX();
        auto obstacles = obstaclesNear(this, x, x + s.dx * (s_ticks + 400));
        Body body { x, p->getPositionY(), p->m_vehicleSize, p->m_isUpsideDown ? -1.f : 1.f };
        int delay = bestDelay(body, it->second, obstacles, s.dx, s_ticks);
        if (delay == 0) debug("click: jumping now looks safe");
        if (delay < 0) {
            debug("jumping now would die, and no delay up to " + std::to_string(s_ticks) + " ticks helps");
        }
        return std::max(delay, 0);
    }

    void handleButton(bool down, int button, bool isPlayer1) {
        if (s_injecting || button != 1 || !isPlayer1 || !m_player1
            || static_cast<GJBaseGameLayer*>(PlayLayer::get()) != this) {
            return GJBaseGameLayer::handleButton(down, button, isPlayer1);
        }
        if (down) {
            ++s_presses;
            s.down = true;
            s.wait = 0;
            s.release = 0;
            int delay = s_enabled ? this->chooseDelay() : 0;
            if (delay > 0) {
                s.wait = delay;
                s.held = 0;
                debug(">>> jumping now would die: waiting " + std::to_string(delay) + " ticks");
                return;
            }
        } else {
            s.down = false;
            if (s.wait > 0) return; // sent after the delayed press
        }
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }

    // Measure the speed and the shape of real jumps.
    void observe() {
        auto p = m_player1;
        float x = p->getPositionX(), y = p->getPositionY();
        float up = p->m_isUpsideDown ? -1.f : 1.f;
        if (s.hasLast) s.dx = x - s.lastX;

        bool usable = isCube(p) && !p->m_isDead
            && !(p->m_touchingRings && p->m_touchingRings->count() > 0);
        if (!usable) {
            s.recording = false;
        } else if (s.recording) {
            if (keyFor(p) != s.key) {
                s.recording = false;
            } else if (p->m_isOnGround) {
                s.recording = false; // the landing tick itself is not kept
                auto& best = s_arcs[s.key];
                if (s.arc.size() > 20 && s.arc.size() > best.size()) {
                    best = s.arc;
                    debug("jump measured (" + std::to_string(best.size()) + " ticks): prediction ready");
                }
            } else {
                s.arc.push_back((y - s.takeoff) * up);
            }
        } else if (s.hasLast && s.wasGround && !p->m_isOnGround && s.down
            && (y - s.lastY) * up > .5f) {
            s.recording = true;
            s.takeoff = s.lastY;
            s.key = keyFor(p);
            s.arc = { 0.f, (y - s.lastY) * up };
        }

        s.lastX = x;
        s.lastY = y;
        s.hasLast = true;
        s.wasGround = p->m_isOnGround;
    }

    void saverTick() {
        this->observe();
        if (s.watch > 0) {
            if (m_player1->m_isDead) {
                s.watch = 0;
                debug("died anyway: the prediction was wrong");
            } else if (--s.watch == 0) {
                debug("*** SAVE! Delayed the jump and you're still alive ***");
            }
        }
        if (s.wait > 0) {
            if (s.down) ++s.held;
            if (--s.wait == 0) {
                ++s_delayed;
                s.watch = 120;
                this->inject(true);
                // Already let go: release after the same length of time.
                if (!s.down) s.release = std::max(s.held, 1);
            }
        } else if (s.release > 0 && --s.release == 0) {
            this->inject(false);
        }
    }

    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        if (!isHalfTick && m_player1 && static_cast<GJBaseGameLayer*>(PlayLayer::get()) == this) {
            this->saverTick();
        }
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
    }
};

class $modify(PlayLayer) {
    // Runs when a level is left, so the next level measures its own jump.
    void onQuit() {
        s_arcs.clear();
        s = {};
        PlayLayer::onQuit();
    }

    void resetLevel() {
        if (s.watch > 0) debug("died or restarted right after a delayed jump");
        s = {};
        PlayLayer::resetLevel();
    }
};
