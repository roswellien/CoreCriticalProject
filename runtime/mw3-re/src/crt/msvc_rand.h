#pragma once
#include <cstdint>
#include <optional>

// The original links MSVCRT's rand()/srand(). Random choices (music cues, AI,
// damage spread) must draw the same sequence, so the rebuild uses this instead of
// the host C library, whose rand() differs on every platform.
namespace crt {

void msvc_srand(uint32_t seed);
int msvc_rand();  // 0..32767, same sequence as MSVCRT for the same seed

uint32_t msvc_rand_state(); // Read-only state for bounded simulation-invariance
                            // checks; does not advance RNG.
// Ours (#781): read-only drawn-frame RNG state for photo-mode invariance tests.
uint32_t msvc_drawn_rand_state();

// The game seeds from the clock (time(), as the exe at 0x00501ab0, 0x00508fc0
// and 0x0049aca0), so no two runs draw alike. For the tests only (the
// headless ones and mw3's --seed): while set, msvc_srand takes this in place
// of the seed it is given, so a run repeats bit for bit. Never set in play.
std::optional<uint32_t>& rand_fixed_seed();

// Ours (#485, docs/fixed-step.md): while one of these is alive, msvc_rand()
// draws from a second state, so drawn-frame effects (smoke, weather, the HUD)
// never use up the simulation's numbers; at a higher frame rate they draw more
// often, and on the shared state that changed the AI's and the weapons' rolls.
// Both states are seeded together by msvc_srand. Main thread only, like the rest.
class DrawnFrameRandom {
 public:
  DrawnFrameRandom();
  ~DrawnFrameRandom();
  DrawnFrameRandom(const DrawnFrameRandom&) = delete;
  DrawnFrameRandom& operator=(const DrawnFrameRandom&) = delete;

 private:
  bool was_drawn_frame_;
};

// Ours (#781): while alive, photo-frame drawing cannot advance either the
// simulation RNG or the ordinary drawn-frame RNG. Restores both states and the
// active-stream selection on scope exit, including exceptional exits.
class PhotoFrameRandom {
  public:
    PhotoFrameRandom();
    ~PhotoFrameRandom();
    PhotoFrameRandom(const PhotoFrameRandom &) = delete;
    PhotoFrameRandom &operator=(const PhotoFrameRandom &) = delete;

  private:
    uint32_t saved_seed_;
    uint32_t saved_drawn_frame_seed_;
    bool saved_in_drawn_frame_;
};

// Ours (BT-47, docs/fixed-clock.md): while set, msvc_rand draws from a second sequence of its own. The fixed clock's
// drawing sets it, so the game's own sequence is the same however many frames are drawn between its steps.
bool& rand_draw_stream();
uint32_t rand_state();  // the game's own sequence's seed now (the tests' state digest)

}  // namespace crt
