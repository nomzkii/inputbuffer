#pragma once

// Pure buffering logic, kept free of game types so it can be tested on its own.
struct InputBuffer {
    enum class Action { None, Press, Release };

    int ticksLeft = 0;      // > 0 while an early click is stored
    bool held = false;      // is the player physically holding jump?
    int releaseIn = 0;      // > 0 while a replayed click is being held
    int heldTicks = 0;      // how long the stored click was really held

    void press(bool canBuffer, int ticks) {
        held = true;
        releaseIn = 0;          // never release a real hold
        heldTicks = 0;
        ticksLeft = canBuffer ? ticks : 0;
    }

    void release() {
        held = false;           // a stored click survives an early release
    }

    // Call once before each physics tick. keepLength replays the click for as
    // long as it was held (Wave), instead of as a one-tick tap.
    Action tick(bool canJump, bool keepLength = false) {
        if (releaseIn > 0) {
            return --releaseIn == 0 ? Action::Release : Action::None;
        }
        if (ticksLeft <= 0) return Action::None;
        if (canJump) {
            ticksLeft = 0;                  // one click, one jump
            if (held) return Action::None;  // vanilla hold already jumps
            releaseIn = keepLength && heldTicks > 1 ? heldTicks : 1;
            return Action::Press;
        }
        --ticksLeft;
        if (held) ++heldTicks;
        return Action::None;
    }
};
