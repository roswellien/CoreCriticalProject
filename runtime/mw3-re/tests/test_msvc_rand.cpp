#include <stdexcept>

#include "check.h"
#include "crt/msvc_rand.h"

// MSVCRT's first values with the default seed of 1 (documented, and the values every
// Visual C++ program of the era produced without calling srand).
TEST(msvc_rand_default_seed_sequence) {
  crt::msvc_srand(1);
  EXPECT(crt::msvc_rand() == 41);
  EXPECT(crt::msvc_rand() == 18467);
  EXPECT(crt::msvc_rand() == 6334);
  EXPECT(crt::msvc_rand() == 26500);
  EXPECT(crt::msvc_rand() == 19169);
}

// #485: draws inside a DrawnFrameRandom never move the simulation's sequence,
// however many there are, and without one the sequence is MSVCRT's as before.
TEST(msvc_rand_drawn_frame_draws_leave_the_simulation_sequence) {
  crt::msvc_srand(1);
  EXPECT(crt::msvc_rand() == 41);
  {
    crt::DrawnFrameRandom drawn_frame;
    for (int i = 0; i < 1000; ++i) crt::msvc_rand();
  }
  EXPECT(crt::msvc_rand() == 18467);
  EXPECT(crt::msvc_rand() == 6334);
}

TEST(msvc_rand_drawn_frame_state_is_seeded_with_the_simulation) {
  crt::msvc_srand(1);
  crt::DrawnFrameRandom drawn_frame;
  EXPECT(crt::msvc_rand() == 41);
  {
    crt::DrawnFrameRandom nested;  // leaving a nested one keeps the drawn frame's state
  }
  EXPECT(crt::msvc_rand() == 18467);
}

// Ours (#781): PhotoFrameRandom restores both simulation and drawn-frame states
// plus the active-stream selection across nested scopes and exceptional exits.
TEST(msvc_rand_photo_frame_restores_both_states_nested_and_exception) {
    crt::msvc_srand(1);
    EXPECT(crt::msvc_rand() == 41);
    {
        crt::DrawnFrameRandom drawn;
        EXPECT(crt::msvc_rand() == 41);
        EXPECT(crt::msvc_rand() == 18467);
    }
    const uint32_t sim_before = crt::msvc_rand_state();
    const uint32_t drawn_before = crt::msvc_drawn_rand_state();
    EXPECT(sim_before != drawn_before);

    // Outside DrawnFrameRandom: photo draws must leave both states and simulation selection intact.
    {
        crt::PhotoFrameRandom photo;
        for (int i = 0; i < 64; ++i)
            crt::msvc_rand();
        {
            crt::PhotoFrameRandom nested_photo;
            crt::msvc_srand(999);
            for (int i = 0; i < 16; ++i)
                crt::msvc_rand();
        }
        EXPECT(crt::msvc_rand_state() == sim_before);
    }
    EXPECT(crt::msvc_rand_state() == sim_before);
    EXPECT(crt::msvc_drawn_rand_state() == drawn_before);
    // Active stream must still be simulation: next draw is 18467 (second from seed 1).
    EXPECT(crt::msvc_rand() == 18467);

    // Inside DrawnFrameRandom: photo draws must restore both states and keep drawn-frame selection.
    {
        crt::DrawnFrameRandom drawn;
        const uint32_t sim_in_drawn = crt::msvc_rand_state();
        const uint32_t drawn_in_drawn = crt::msvc_drawn_rand_state();
        bool caught = false;
        try {
            crt::PhotoFrameRandom photo;
            for (int i = 0; i < 32; ++i)
                crt::msvc_rand();
            throw std::runtime_error("photo draw failed");
        } catch (const std::runtime_error &) {
            caught = true;
        }
        EXPECT(caught);
        EXPECT(crt::msvc_rand_state() == sim_in_drawn);
        EXPECT(crt::msvc_drawn_rand_state() == drawn_in_drawn);
        // Active stream must still be drawn-frame: next draw is 6334 (third from seed 1).
        EXPECT(crt::msvc_rand() == 6334);
    }
    // Simulation stream resumes at 6334 (third from seed 1).
    EXPECT(crt::msvc_rand() == 6334);
}

#include <cmath>

#include "crt/msvc_math.h"

TEST(msvc_ftol_truncates_and_wraps) {
  EXPECT(crt::msvc_ftol(2.9) == 2);
  EXPECT(crt::msvc_ftol(-2.9) == -2);
  EXPECT(crt::msvc_ftol(3e9) == -1294967296);
  EXPECT(crt::msvc_ftol(1e20) == 0);
  EXPECT(crt::msvc_ftol(std::nan("")) == 0);
  EXPECT(crt::msvc_ftol64(-1e20) == INT64_MIN);
}
