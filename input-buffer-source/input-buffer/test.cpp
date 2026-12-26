#include "src/buffer.hpp"
#include <cassert>
#include <cstdio>
#include <initializer_list>
using A = InputBuffer::Action;

// tap in the air, land after `landAfter` ticks; count replayed jumps
int run(int ticks, int landAfter) {
    InputBuffer b; b.press(true, ticks); b.release();
    int jumps = 0;
    for (int i = 0; i < 100; ++i) jumps += b.tick(i >= landAfter) == A::Press;
    return jumps;
}

int main() {
    for (int t : {1, 2, 4, 8, 16}) {
        for (int d = 0; d < t; ++d) assert(run(t, d) == 1); // inside window: exactly once
        assert(run(t, t) == 0);                             // too early: expired
    }
    InputBuffer ground; ground.press(false, 4);             // normal jump
    for (int i = 0; i < 10; ++i) assert(ground.tick(true) == A::None);
    InputBuffer hold; hold.press(true, 4);                  // still holding: vanilla jumps
    for (int i = 0; i < 10; ++i) assert(hold.tick(i > 1) == A::None);
    InputBuffer again; again.press(true, 4); again.release();
    assert(again.tick(true) == A::Press);
    again.press(false, 4);                                  // real hold cancels fake release
    assert(again.tick(true) == A::None);
    // early tap held 3 ticks, then a Wave portal on tick 6
    for (int t : {8, 16}) {
        InputBuffer w; w.press(true, t);
        for (int i = 0; i < 3; ++i) assert(w.tick(false) == A::None);
        w.release();
        for (int i = 3; i < 6; ++i) assert(w.tick(false) == A::None);
        assert(w.tick(true, true) == A::Press);
        assert(w.tick(true, true) == A::None);
        assert(w.tick(true, true) == A::None);
        assert(w.tick(true, true) == A::Release);
        for (int i = 0; i < 20; ++i) assert(w.tick(true, true) == A::None);
    }
    InputBuffer late; late.press(true, 2); late.release();  // portal too far
    late.tick(false); late.tick(false);
    assert(late.tick(true, true) == A::None);
    InputBuffer through; through.press(true, 8);            // held through portal
    assert(through.tick(true, true) == A::None && through.ticksLeft == 0);
    std::puts("all buffer tests passed");
}
