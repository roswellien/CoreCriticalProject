#include "check.h"
#include "gamez/zclass/cls_node.h"

// Built into its own program, mw3early_exit_checks, because it ends the process on purpose. CTest
// expects that program to fail and to name this test (tests/main.cpp, fail_if_exit_came_early).
TEST(early_exit_is_reported_as_a_failure) { zcls::gamez_abort("Deliberate abort. "); }
