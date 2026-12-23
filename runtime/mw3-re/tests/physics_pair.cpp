#include "check.h"
#include "mech3/fixed_step.h"

#include <cfenv>
#include <cinttypes>
#include <clocale>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <locale>
#include <optional>
#include <string>

#if defined(__has_include)
#if __has_include("crt/rand.h")
#include "crt/rand.h"
#elif __has_include("crt/msvc_rand.h")
#include "crt/msvc_rand.h"
#elif __has_include("crt/crt.h")
#include "crt/crt.h"
#elif __has_include("crt.h")
#include "crt.h"
#else
namespace crt {
void msvc_srand(uint32_t seed);
std::optional<uint32_t>& rand_fixed_seed();
}  // namespace crt
#endif
#else
namespace crt {
void msvc_srand(uint32_t seed);
std::optional<uint32_t>& rand_fixed_seed();
}  // namespace crt
#endif

namespace {

constexpr const char* kReferenceCase = "mw3_pair_reference";
constexpr const char* kCandidateCase = "mw3_pair_candidate";
constexpr const char* kSchemaVersion = "mw3_physics_pair_v1";
constexpr const char* kScenarioName = "fixed_step_clock_v1";
constexpr uint32_t kExpectedSeed = 1u;

bool ReadEnv(const char* name, std::string& out) {
#if defined(_MSC_VER)
  char* value = nullptr;
  size_t len = 0;
  if (_dupenv_s(&value, &len, name) != 0 || value == nullptr) {
    return false;
  }
  out.assign(value);
  std::free(value);
  return true;
#else
  const char* value = std::getenv(name);
  if (value == nullptr) {
    return false;
  }
  out.assign(value);
  return true;
#endif
}

bool IsSafeAsciiToken(const std::string& value) {
  if (value.empty() || value.size() > 128) {
    return false;
  }
  for (unsigned char ch : value) {
    const bool ok =
      (ch >= '0' && ch <= '9') ||
      (ch >= 'A' && ch <= 'Z') ||
      (ch >= 'a' && ch <= 'z') ||
      ch == '_' || ch == '-' || ch == '.';
    if (!ok) {
      return false;
    }
  }
  return true;
}

bool IsLowerHex(const std::string& value, size_t expected_len) {
  if (value.size() != expected_len) {
    return false;
  }
  for (unsigned char ch : value) {
    const bool ok =
      (ch >= '0' && ch <= '9') ||
      (ch >= 'a' && ch <= 'f');
    if (!ok) {
      return false;
    }
  }
  return true;
}

uint32_t Int32Bits(int value) {
  const int32_t narrowed = static_cast<int32_t>(value);
  uint32_t bits = 0;
  std::memcpy(&bits, &narrowed, sizeof(bits));
  return bits;
}

uint32_t FloatBits(float value) {
  uint32_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  return bits;
}

uint64_t DoubleBits(double value) {
  uint64_t bits = 0;
  std::memcpy(&bits, &value, sizeof(bits));
  return bits;
}

struct TraceEmitter {
  uint32_t record_count = 0;
  uint32_t sample_count = 0;

  void Header(const char* key, const char* value) const {
    std::printf("MW3_PAIR_HEADER %s %s\n", key, value);
  }

  void RecordU32(uint32_t sample,
                 const char* phase,
                 const char* object,
                 const char* field,
                 uint32_t bits) {
    std::printf("MW3_PAIR_RECORD %u %s %s %s %08" PRIx32 "\n",
                sample, phase, object, field, bits);
    ++record_count;
  }

  void RecordU64(uint32_t sample,
                 const char* phase,
                 const char* object,
                 const char* field,
                 uint64_t bits) {
    std::printf("MW3_PAIR_RECORD %u %s %s %s %016" PRIx64 "\n",
                sample, phase, object, field, bits);
    ++record_count;
  }

  void RecordFeed(uint32_t sample,
                  const char* phase,
                  const char* object,
                  double dt,
                  int admissions,
                  float alpha) {
    RecordU64(sample, phase, object, "dt_f64", DoubleBits(dt));
    RecordU32(sample, phase, object, "admissions_i32", Int32Bits(admissions));
    RecordU32(sample, phase, object, "alpha_f32", FloatBits(alpha));
    sample_count = sample + 1;
  }

  void RecordReset(uint32_t sample,
                   const char* phase,
                   const char* object,
                   float alpha) {
    RecordU32(sample, phase, object, "alpha_f32", FloatBits(alpha));
    sample_count = sample + 1;
  }

  void Footer() const {
    std::printf("MW3_PAIR_END records %u samples %u\n",
                record_count, sample_count);
    std::fflush(stdout);
  }
};

struct FixedSeedGuard {
  std::optional<uint32_t> previous;

  explicit FixedSeedGuard(uint32_t seed)
      : previous(crt::rand_fixed_seed()) {
    crt::rand_fixed_seed() = seed;
    crt::msvc_srand(seed);
  }

  ~FixedSeedGuard() {
    crt::rand_fixed_seed() = previous;
  }
};

// Shared deterministic clock scenario executed by both role entry points.
void RunPairScenario(const char* role) {
  std::setlocale(LC_ALL, "C");
  std::locale::global(std::locale::classic());
  EXPECT(std::fesetround(FE_TONEAREST) == 0);
  EXPECT(std::fegetround() == FE_TONEAREST);

  std::string nonce;
  std::string seed_str;
  std::string binary_sha256;
  std::string source_sha;
  EXPECT(ReadEnv("MW3_PAIR_NONCE", nonce));
  EXPECT(ReadEnv("MW3_PAIR_SEED", seed_str));
  EXPECT(ReadEnv("MW3_PAIR_BINARY_SHA256", binary_sha256));
  EXPECT(ReadEnv("MW3_PAIR_SOURCE_SHA", source_sha));

  EXPECT(IsSafeAsciiToken(nonce));
  EXPECT(seed_str == "1");
  EXPECT(IsLowerHex(binary_sha256, 64));
  EXPECT(IsSafeAsciiToken(source_sha));

  std::srand(kExpectedSeed);
  FixedSeedGuard seed_guard(kExpectedSeed);

  TraceEmitter trace;
  trace.Header("schema", kSchemaVersion);
  trace.Header("scenario", kScenarioName);
  trace.Header("role", role);
  trace.Header("nonce", nonce.c_str());
  trace.Header("seed", "1");
  trace.Header("binary_sha256", binary_sha256.c_str());
  trace.Header("source_sha", source_sha.c_str());

  // Main hitch-and-reset sequence on one FixedStep clock.
  mech3::FixedStep main_clock;

  const double dt0 = 1.0 / 60.0;
  const int adm0 = main_clock.feed(dt0);
  EXPECT(adm0 == 0);
  trace.RecordFeed(0, "feed", "clock_main", dt0, adm0, main_clock.alpha());

  const double dt1 = 1.0 / 60.0;
  const int adm1 = main_clock.feed(dt1);
  EXPECT(adm1 == 1);
  trace.RecordFeed(1, "feed", "clock_main", dt1, adm1, main_clock.alpha());

  const double dt2 = 0.03;
  const int adm2 = main_clock.feed(dt2);
  EXPECT(adm2 == 0);
  trace.RecordFeed(2, "feed", "clock_main", dt2, adm2, main_clock.alpha());

  const double dt3 = 5.0;
  const int adm3 = main_clock.feed(dt3);
  EXPECT(adm3 == 4);
  trace.RecordFeed(3, "feed", "clock_main", dt3, adm3, main_clock.alpha());

  main_clock.reset();
  const float alpha_reset = main_clock.alpha();
  EXPECT(alpha_reset == 0.0f);
  trace.RecordReset(4, "reset", "clock_main", alpha_reset);

  const double dt5 = 1.0 / 30.0;
  const int adm5 = main_clock.feed(dt5);
  EXPECT(adm5 == 1);
  trace.RecordFeed(5, "feed", "clock_main", dt5, adm5, main_clock.alpha());

  // Both sides of the 1 ns admission allowance on fresh clocks.
  mech3::FixedStep clock_below;
  const double dt_below = mech3::FixedStep::kStepSeconds - 2e-9;
  const int adm_below = clock_below.feed(dt_below);
  EXPECT(adm_below == 0);
  trace.RecordFeed(6, "allowance_below", "clock_below",
                   dt_below, adm_below, clock_below.alpha());

  mech3::FixedStep clock_above;
  const double dt_above = mech3::FixedStep::kStepSeconds - 0.5e-9;
  const int adm_above = clock_above.feed(dt_above);
  EXPECT(adm_above == 1);
  trace.RecordFeed(7, "allowance_above", "clock_above",
                   dt_above, adm_above, clock_above.alpha());

  trace.Footer();
}

void RunReferencePairCase() {
  RunPairScenario("reference");
}

void RunCandidatePairCase() {
  RunPairScenario("candidate");
}

// Register only when MW3_TEST matches one of the pair cases exactly.
struct PairCaseRegistrar {
  PairCaseRegistrar() {
    std::string filter;
    if (!ReadEnv("MW3_TEST", filter)) {
      return;
    }
    if (filter == kReferenceCase) {
      check::Register(kReferenceCase, RunReferencePairCase);
    } else if (filter == kCandidateCase) {
      check::Register(kCandidateCase, RunCandidatePairCase);
    }
  }
};

const PairCaseRegistrar kPairCaseRegistrar;

}  // namespace
