#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include "buffer.hpp"

using namespace geode::prelude;

// ---------------------------------------------------------------- settings

static std::atomic<bool> s_enabled = true;
static std::atomic<bool> s_debug = true;
static std::atomic<bool> s_waveHold = true;
static std::atomic<int> s_ticks = 4;
static std::atomic<int> s_fullTicks = 0, s_halfTicks = 0, s_presses = 0, s_fired = 0;

// 48 is there for testing: 0.2 s, long enough to see the effect by hand.
static constexpr int CHOICES[] { 1, 2, 4, 8, 16, 48 };

// ---------------------------------------------------------------- console

#ifdef GEODE_IS_WINDOWS
static FILE* s_out = nullptr;

static void say(std::string const& text) {
    if (!s_out) return;
    std::fprintf(s_out, "%s\n", text.c_str());
    std::fflush(s_out);
}

static void showMenu() {
    say("\n===== INPUT BUFFER v2 =====");
    for (int i = 0; i < 6; ++i) {
        say(std::to_string(i + 1) + ". " + std::to_string(CHOICES[i]) + " tick"
            + (CHOICES[i] == 1 ? "" : "s") + (CHOICES[i] == 48 ? " (test)" : "")
            + (CHOICES[i] == s_ticks ? "   <-- selected" : ""));
    }
    say(std::string("t = buffer on/off (now ") + (s_enabled ? "ON)" : "OFF)"));
    say(std::string("d = debug messages (now ") + (s_debug ? "ON)" : "OFF)"));
    say(std::string("w = wave: stretch short taps to the selected ticks (now ")
        + (s_waveHold ? "ON)" : "OFF)"));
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
    } else if (c == 'w') {
        s_waveHold = !s_waveHold;
    } else if (c == 'd') {
        s_debug = !s_debug;
    } else if (c == 's') {
        say("full ticks: " + std::to_string(s_fullTicks)
            + ", half ticks: " + std::to_string(s_halfTicks)
            + ", jump presses seen: " + std::to_string(s_presses)
            + ", buffered jumps: " + std::to_string(s_fired));
        return;
    } else {
        say("Unknown command.");
    }
    queueInMainThread([] {
        Mod::get()->setSavedValue("enabled", s_enabled.load());
        Mod::get()->setSavedValue("ticks", s_ticks.load());
        Mod::get()->setSavedValue("debug", s_debug.load());
        Mod::get()->setSavedValue("wave-hold", s_waveHold.load());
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
    s_waveHold = Mod::get()->getSavedValue<bool>("wave-hold", true);
    int saved = Mod::get()->getSavedValue<int>("ticks", 4);
    for (int choice : CHOICES) {
        if (choice == saved) s_ticks = saved;
    }
    openConsole();
}

// ---------------------------------------------------------------- gameplay

// One per control: [0] player 1 input, [1] player 2 input.
struct Side {
    InputBuffer buffer;
    bool down = false;  // is the real key/mouse held?
    int downTicks = 0;  // how long it has been held
    int stretch = 0;    // ticks until a delayed Wave release is sent
    int watch = 0;      // ticks until a buffered click counts as a save
    int lateBy = -1;    // >= 0 after a click expired, until landing
};

static Side s_sides[2];
static bool s_injecting = false; // true while the mod sends its own input

// Is the player touching an orb it has not used yet?
static bool ringReady(PlayerObject* p) {
    auto rings = p->m_touchingRings;
    if (!rings) return false;
    for (unsigned int i = 0; i < rings->count(); ++i) {
        auto ring = static_cast<GameObject*>(rings->objectAtIndex(i));
        if (ring && !ring->hasBeenActivatedByPlayer(p)) return true;
    }
    return false;
}

// What the icons driven by one control are doing right now.
struct State {
    bool wave = false;   // at least one is a Wave
    bool flying = false; // ship, UFO or swing
    bool ground = false; // cube, ball, robot or spider
    bool usable = false; // one of those can use a click now (floor or orb)
    bool dead = false;
};

class $modify(BufferLayer, GJBaseGameLayer) {
    State state(int side) {
        State st;
        // On normal levels one control drives both icons in dual mode.
        bool both = m_gameState.m_isDualMode
            && !(m_levelSettings && m_levelSettings->m_twoPlayerMode);
        PlayerObject* players[2] { m_player1, m_player2 };
        for (int i = 0; i < 2; ++i) {
            auto p = players[i];
            if (!p || (both ? false : i != side)) continue;
            st.dead |= p->m_isDead;
            if (p->m_isDart) {
                st.wave = true;
            } else if (p->m_isShip || p->m_isBird || p->m_isSwing) {
                st.flying = true;
            } else {
                st.ground = true;
                if (!p->m_isDashing && (p->m_isOnGround || ringReady(p))) st.usable = true;
            }
        }
        return st;
    }

    void inject(bool down, int side) {
        s_injecting = true;
        this->handleButton(down, 1, side == 0);
        s_injecting = false;
    }

    void handleButton(bool down, int button, bool isPlayer1) {
        auto playLayer = static_cast<GJBaseGameLayer*>(PlayLayer::get());
        if (s_injecting || button != 1 || playLayer != this) {
            return GJBaseGameLayer::handleButton(down, button, isPlayer1);
        }
        int i = isPlayer1 ? 0 : 1;
        auto& side = s_sides[i];
        auto st = this->state(i);

        if (down) {
            ++s_presses;
            // A stretched release is still waiting: send it before the new press.
            if (side.stretch > 0) {
                side.stretch = 0;
                this->inject(false, i);
            }
            bool early = s_enabled && st.ground && !st.usable && !st.wave && !st.flying;
            side.buffer.press(early, s_ticks);
            side.down = true;
            side.downTicks = 0;
            side.lateBy = -1;
            if (early) {
                debug("click in the air: stored for " + std::to_string(s_ticks) + " ticks");
            } else if (!s_enabled) {
                debug("click: buffer is OFF");
            } else if (st.wave) {
                debug("wave: click goes straight through");
            } else if (st.usable) {
                debug("click: on floor or orb, works right away");
            } else {
                debug("click: ship/UFO/swing, not buffered");
            }
        } else {
            side.buffer.release();
            side.down = false;
            if (s_enabled && s_waveHold && st.wave && side.downTicks < s_ticks) {
                side.stretch = s_ticks - side.downTicks;
                ++s_fired;
                debug(">>> wave tap stretched from " + std::to_string(side.downTicks)
                    + " to " + std::to_string(s_ticks) + " ticks");
                return; // the release is sent later
            }
        }
        GJBaseGameLayer::handleButton(down, button, isPlayer1);
    }

    void bufferTick(int i) {
        auto& side = s_sides[i];
        auto st = this->state(i);

        if (side.down) ++side.downTicks;
        if (side.stretch > 0 && --side.stretch == 0) this->inject(false, i);

        if (side.watch > 0) {
            if (st.dead) {
                side.watch = 0;
                debug("died right after the buffered jump");
            } else if (--side.watch == 0) {
                debug("*** SAVE! The buffered jump worked and you're still alive ***");
            }
        }
        if (side.lateBy >= 0) {
            ++side.lateBy;
            if (st.usable) {
                debug("  (you could have jumped " + std::to_string(side.lateBy)
                    + " ticks after it expired)");
                side.lateBy = -1;
            }
        }

        auto& buffer = side.buffer;
        if (!s_enabled || st.flying) buffer.ticksLeft = 0;
        bool waiting = buffer.ticksLeft > 0;
        auto action = buffer.tick(st.usable || st.wave, st.wave);

        if (action == InputBuffer::Action::Press) {
            // In Wave a tap stored before the portal gets the minimum length too.
            if (st.wave && s_waveHold) {
                buffer.releaseIn = std::max<int>(buffer.releaseIn, s_ticks);
            }
            ++s_fired;
            side.watch = 240; // about one second
            debug(">>> BUFFERED JUMP");
            this->inject(true, i);
        } else if (action == InputBuffer::Action::Release) {
            this->inject(false, i);
        } else if (waiting && buffer.ticksLeft == 0 && !buffer.held) {
            debug("stored click expired: you clicked too early");
            side.lateBy = 0;
        }
    }

    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        // Before the game's own step, so a replayed click happens this tick.
        ++(isHalfTick ? s_halfTicks : s_fullTicks);
        if (!isHalfTick && static_cast<GJBaseGameLayer*>(PlayLayer::get()) == this) {
            this->bufferTick(0);
            this->bufferTick(1);
        }
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
    }
};

class $modify(PlayLayer) {
    void resetLevel() {
        // Drop stored clicks on death/restart.
        for (auto& side : s_sides) {
            if (side.watch > 0) debug("died or restarted right after the buffered jump");
            side = {};
        }
        PlayLayer::resetLevel();
    }
};
