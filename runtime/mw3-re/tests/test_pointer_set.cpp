#include <cstdint>
#include <random>
#include <unordered_set>

#include "check.h"
#include "frontend/core_critical/pointer_set.hpp"

// The table counts each block of memory in a drawing packet once. Missing one, or
// counting one twice, would make the renderer hold more or less than its limit.
TEST(pointer_set_answers_as_a_standard_set_does) {
  cc_mw3_re::PointerSet table;
  std::mt19937 random(1);  // A fixed seed: every run tries the same addresses.
  constexpr std::uintptr_t first_block = 0x20000, block_size = 64;
  int wrong_answers = 0;
  for (int round = 0; round < 200; ++round) {
    table.clear();
    std::unordered_set<const void*> expected;
    const unsigned asks = random() % 700;  // Enough to make the table grow.
    for (unsigned ask = 0; ask < asks; ++ask) {
      const void* address =
          reinterpret_cast<const void*>(first_block + random() % 400 * block_size);
      if (table.insert(address) != expected.insert(address).second) ++wrong_answers;
    }
  }
  EXPECT(wrong_answers == 0);
}

TEST(pointer_set_forgets_what_it_saw_when_cleared) {
  cc_mw3_re::PointerSet table;
  const int first = 0, second = 0;
  EXPECT(table.insert(&first));
  EXPECT(!table.insert(&first));
  EXPECT(table.insert(&second));
  table.clear();
  EXPECT(table.insert(&first));
  EXPECT(table.insert(&second));
}
