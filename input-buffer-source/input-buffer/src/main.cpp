#include <Geode/Geode.hpp>
#include <Geode/modify/GJBaseGameLayer.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/PlayerObject.hpp>
#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include "buffer.hpp"

using namespace geode::prelude;

// ---------------------------------------------------------------- settings

static std::atomic<bool> s_enabled = true;
static std::atomic<bool> s_debug = true;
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
    say("\n===== INPUT BUFFER =====");
    for (int i = 0; i < 6; ++i) {
        say(std::to_string(i + 1) + ". " + std::to_string(CHOICES[i]) + " tick"
            + (CHOICES[i] == 1 ? "" : "s") + (CHOICES[i] == 48 ? " (test)" : "")
            + (CHOICES[i] == s_ticks ? "   <-- selected" : ""));
    }
    say(std::string("t = buffer on/off (now ") + (s_enabled ? "ON)" : "OFF)"));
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

// Modes where a jump has to wait for the ground (cube, ball, robot, spider).
static bool isGroundMode(PlayerObject* p) {
    return !p->m_isShip && !p->m_isBird && !p->m_isDart && !p->m_isSwing;
}

class $modify(BufferPlayer, PlayerObject) {
    struct Fields {
        InputBuffer buffer;
        bool replaying = false;
        int watch = 0;      // ticks left until a buffered jump counts as a save
        int lateBy = -1;    // >= 0 after a click expired, until landing
    };

    bool pushButton(PlayerButton button) {
        if (button == PlayerButton::Jump && !m_fields->replaying) {
            ++s_presses;
            bool onOrb = m_touchingRings && m_touchingRings->count() > 0;
            bool early = s_enabled && isGroundMode(this) && !m_isOnGround
                && !m_isDashing && !onOrb;
            m_fields->buffer.press(early, s_ticks);
            m_fields->lateBy = -1;
            if (early) {
                debug("click in the air: stored for " + std::to_string(s_ticks) + " ticks");
            } else if (!s_enabled) {
                debug("click: not stored (buffer is OFF)");
            } else if (m_isOnGround) {
                debug("click: on the ground, normal jump");
            } else {
                debug("click: not stored (orb, dash or flying mode)");
            }
        }
        return PlayerObject::pushButton(button);
    }

    bool releaseButton(PlayerButton button) {
        if (button == PlayerButton::Jump && !m_fields->replaying) {
            m_fields->buffer.release();
        }
        return PlayerObject::releaseButton(button);
    }

    void report() {
        auto& f = *m_fields.self();
        if (f.watch > 0) {
            if (m_isDead) {
                f.watch = 0;
                debug("died right after the buffered jump");
            } else if (--f.watch == 0) {
                debug("*** SAVE! The buffered jump worked and you're still alive ***");
            }
        }
        if (f.lateBy >= 0) {
            ++f.lateBy;
            if (m_isOnGround) {
                debug("  (you landed " + std::to_string(f.lateBy) + " ticks after it expired)");
                f.lateBy = -1;
            }
        }
    }

    void bufferTick() {
        auto& buffer = m_fields->buffer;
        report();
        if (!s_enabled || (!isGroundMode(this) && !m_isDart)) {
            buffer.ticksLeft = 0;
        }
        bool ready = (m_isDart || m_isOnGround) && !m_isDashing;
        bool waiting = buffer.ticksLeft > 0;
        auto action = buffer.tick(ready, m_isDart);
        if (waiting && buffer.ticksLeft == 0 && !buffer.held
            && action == InputBuffer::Action::None) {
            debug("stored click expired: you clicked too early");
            m_fields->lateBy = 0;
        }
        if (action == InputBuffer::Action::None) return;

        m_fields->replaying = true;
        if (action == InputBuffer::Action::Press) {
            ++s_fired;
            m_fields->watch = 240; // about one second
            debug(">>> BUFFERED JUMP");
            this->pushButton(PlayerButton::Jump);
        } else {
            this->releaseButton(PlayerButton::Jump);
        }
        m_fields->replaying = false;
    }

    void bufferReset() {
        if (m_fields->watch > 0) debug("died or restarted right after the buffered jump");
        m_fields->buffer = {};
        m_fields->watch = 0;
        m_fields->lateBy = -1;
    }
};

class $modify(GJBaseGameLayer) {
    void processCommands(float dt, bool isHalfTick, bool isLastTick) {
        // Before the game's own step, so a replayed jump happens this tick.
        // Half ticks are skipped so the duration is measured in full ticks.
        ++(isHalfTick ? s_halfTicks : s_fullTicks);
        if (!isHalfTick) {
            if (m_player1) static_cast<BufferPlayer*>(m_player1)->bufferTick();
            if (m_player2) static_cast<BufferPlayer*>(m_player2)->bufferTick();
        }
        GJBaseGameLayer::processCommands(dt, isHalfTick, isLastTick);
    }
};

class $modify(PlayLayer) {
    void resetLevel() {
        // Drop stored clicks on death/restart.
        if (m_player1) static_cast<BufferPlayer*>(m_player1)->bufferReset();
        if (m_player2) static_cast<BufferPlayer*>(m_player2)->bufferReset();
        PlayLayer::resetLevel();
    }
};
