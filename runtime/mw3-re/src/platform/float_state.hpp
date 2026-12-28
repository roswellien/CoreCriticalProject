#pragma once

#include <cfenv>
#include <stdexcept>

#if defined(_MSC_VER) && defined(_M_X64)
#include <xmmintrin.h>
#endif

namespace platform {

// Keeps host arithmetic from leaving floating-point flags or control bits behind for the
// recompiled game code that runs next.
//
// The C runtime's fegetenv and fesetenv took 5% of the main thread in combat, because the
// model hand-off opens several scopes for every surface. On 64-bit Windows the whole state
// is the one MXCSR register, so it is read and written directly there. Elsewhere the
// environment may also hold x87 state, so the standard functions stay.
class FloatStateScope {
  public:
    FloatStateScope() { save(); }
    ~FloatStateScope() { restore(); }
    FloatStateScope(const FloatStateScope &) = delete;
    FloatStateScope &operator=(const FloatStateScope &) = delete;

  private:
#if defined(_MSC_VER) && defined(_M_X64)
    // Real calls, like the runtime functions they replace: inlined into the caller, the
    // compiler would be freer to move its arithmetic across them.
    __declspec(noinline) void save() { saved_ = _mm_getcsr(); }
    __declspec(noinline) void restore() { _mm_setcsr(saved_); }
    unsigned saved_;
#else
    void save() {
        if (std::fegetenv(&saved_) != 0)
            throw std::runtime_error("Cannot preserve the floating-point environment");
    }
    void restore() { std::fesetenv(&saved_); }
    std::fenv_t saved_;
#endif
};

} // namespace platform
