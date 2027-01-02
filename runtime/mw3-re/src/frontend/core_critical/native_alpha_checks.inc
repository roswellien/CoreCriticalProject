void check_native_alpha_zoom_overlap(const std::vector<std::uint32_t> &input);

#include "gamez/zmodel/gmod_bake.h"
#include "gamez/zrender/zrndr_fog.h"
#include "renderer/geometry/native_alpha.hpp"
#include "renderer/geometry/native_alpha_math.hpp"

// Repack the existing oracle corpus rather than manufacturing a smaller domain.
std::vector<std::uint32_t> compact_native_alpha_fixture(const std::vector<std::uint32_t> &source) {
    namespace abi = cc::geometry::alpha;
    abi::validate_words(source);
    std::vector<std::uint32_t> words(source.begin(), source.begin() + abi::header_words);
    const auto append = [&](unsigned at, unsigned count) {
        const auto offset = unsigned(words.size());
        words.insert(words.end(), source.begin() + at, source.begin() + at + count);
        return offset;
    };
    for (auto field : {abi::position_offset, abi::camera_offset})
        words[field] = append(source[field], 3 * source[abi::vertices]);
    for (auto field : {abi::normal_offset, abi::rotated_offset})
        words[field] = append(source[field], 3 * source[abi::normals]);
    words[abi::factor_offset] = append(source[abi::factor_offset], source[abi::vertices]);
    words[abi::polygon_offset] =
        append(source[abi::polygon_offset], abi::polygon_words * source[abi::polygons]);
    constexpr std::array<std::pair<abi::PolygonWord, unsigned>, 5> source_fields{{
        {abi::indices, 1},
        {abi::normal_indices, 1},
        {abi::colours, 3},
        {abi::uv, 2},
        {abi::baked, 1},
    }};
    for (unsigned i = 0; i < source[abi::polygons]; ++i) {
        const auto before = source[abi::polygon_offset] + i * abi::polygon_words;
        const auto after = words[abi::polygon_offset] + i * abi::polygon_words;
        const auto count = source[before + abi::flags] & 255u;
        for (const auto &[field, width] : source_fields) {
            words[after + field] = append(source[before + field], count * width);
        }
    }
    words[abi::point_offset] = unsigned(words.size());
    for (unsigned i = 0; i < 64; ++i)
        words.push_back(source[source[abi::record_offset] + 8 * i + 1]);
    words[abi::input_words] = unsigned(words.size());
    auto output = unsigned(words.size());
    words[abi::record_offset] = output;
    output += abi::capacity * 8;
    for (unsigned i = 0; i < source[abi::polygons]; ++i) {
        const auto polygon = words[abi::polygon_offset] + i * abi::polygon_words;
        words[polygon + abi::output] = output;
        output += abi::capacity * 8;
        words[polygon + abi::output_indices] = output;
        output += (abi::capacity - 2) * 3;
    }
    words[abi::total_words] = output;
    abi::validate_words(words);
    return words;
}

// Serial/parallel comparison uses the actual queued arena path. The deterministic
// corpus fills lanes across model boundaries, including a partial last group.
void check_native_alpha_parallel_batches(const std::vector<std::uint32_t> &seed) {
    namespace abi = cc::geometry::alpha;
    mw34::vkscene::Renderer renderer(
        mw34::vkscene::Renderer::ColorTarget::rgba8, {}, {2, 1, 16, false}, true, {}, true,
        cc_mw3_re::RendererBridgeConfig::from_diagnostic_env(false, false));
    std::vector<std::vector<std::uint32_t>> sources;
    const auto write_float = [](auto &words, unsigned at, float value) {
        words[at] = std::bit_cast<std::uint32_t>(value);
    };
    const auto append = [](auto &words, const auto &values) {
        const auto offset = unsigned(words.size());
        words.resize(words.size() + values.size());
        std::copy(values.begin(), values.end(), words.begin() + offset);
        return offset;
    };
    // These are all reachable needs/fogged/vary tuples, including uniform fog
    // with sub-threshold/no darkness. Unreachable flag combinations are not
    // manufactured by overwriting shader results.
    const std::array<std::array<unsigned, 3>, 12> branches{{
        {0,0,0}, {1,0,0}, {1,1,0}, {1,1,2}, {2,0,0}, {2,2,1},
        {3,0,0}, {3,1,0}, {3,1,2}, {3,2,1}, {3,3,1}, {3,3,3},
    }};
    for (const auto &branch : branches) {
        auto words = seed;
        const auto polygon = words[abi::polygon_offset];
        words[abi::native_inputs] = 1;
        words[abi::needs] = branch[0];
        words[abi::clip_mask] = 0;
        words[abi::cache] = words[abi::refresh_cache] = words[abi::cloud_enabled] = 0;
        words[abi::no_sun] = 1;
        words[polygon + abi::flags] = 256u | 3u;
        write_float(words, abi::ambient, (branch[1] & 2) ? .25f : 1.f);
        for (unsigned i = 0; i < words[abi::vertices] * 3; ++i)
            words[words[abi::camera_offset] + i] = words[words[abi::position_offset] + i];
        for (unsigned i = 0; i < words[abi::vertices]; ++i)
            write_float(words, words[abi::factor_offset] + i,
                        (branch[1] & 1) ? ((branch[2] & 2) ? float(i) * .25f : .25f) : 0.f);
        sources.push_back(std::move(words));
    }
    std::uint32_t random = 5985;
    const auto next = [&] { random = random * 1664525u + 1013904223u; return random; };
    constexpr unsigned counts[] = {1, 2, 31, 32, 33, 65, 97, 129};
    constexpr unsigned arities[] = {3, 4, 5, 8, 16, 64};
    for (unsigned model = 0; model < 16; ++model) {
        auto words = seed;
        words[abi::vertices] = words[abi::normals] = 64;
        words[abi::polygons] = counts[model % 8];
        words[abi::native_inputs] = (model >> 2) & 1;
        words[abi::needs] = model % 4;
        words[abi::model_flags] = ((model & 1) ? 2u : 0u) | ((model & 2) ? 1u : 0u);
        words[abi::light_enabled] = bool(model & 2);
        words[abi::vertex_shading] = bool(model & 4);
        words[abi::cache] = words[abi::refresh_cache] = bool(model & 8);
        words[abi::light_flags] = 256;
        words[abi::no_sun] = (model >> 1) & 1;
        words[abi::cloud_enabled] = 0;
        words[abi::clip_mask] = model % 8 == 0 ? 0u : model % 8 == 1 ? 16u :
                                model % 8 < 6 ? 1u << (model % 8 - 2) : 31u;
        write_float(words, abi::ambient, .25f);
        write_float(words, abi::diffuse, .5f);
        write_float(words, abi::radius, 10000.f);
        words[abi::fog_enabled] = 0;
        write_float(words, abi::edge_start, model == 3 ? 10000.f : 10.f);
        write_float(words, abi::edge_inv, .1f);
        std::vector<std::uint32_t> positions(64 * 3), normals(64 * 3), factors(64);
        for (unsigned i = 0; i < 64; ++i) {
            const float angle = float(i) * .0981747704f;
            positions[3*i] = std::bit_cast<std::uint32_t>(4.f * std::cos(angle));
            positions[3*i+1] = std::bit_cast<std::uint32_t>(4.f * std::sin(angle));
            positions[3*i+2] = std::bit_cast<std::uint32_t>(i == 63 ? 5000.f : .25f + float(i % 4));
            normals[3*i] = std::bit_cast<std::uint32_t>(std::cos(angle));
            normals[3*i+2] = std::bit_cast<std::uint32_t>(-std::sin(angle));
            factors[i] = std::bit_cast<std::uint32_t>(float(i % 4) * .25f);
        }
        words[abi::position_offset] = append(words, positions);
        words[abi::normal_offset] = append(words, normals);
        words[abi::camera_offset] = append(words, positions);
        words[abi::rotated_offset] = append(words, normals);
        words[abi::factor_offset] = append(words, factors);
        const auto table = unsigned(words.size());
        words[abi::polygon_offset] = table;
        words.resize(words.size() + words[abi::polygons] * abi::polygon_words);
        for (unsigned polygon = 0; polygon < words[abi::polygons]; ++polygon) {
            const unsigned count = arities[next() % 6];
            const auto at = table + polygon * abi::polygon_words;
            words[at + abi::flags] = count | (polygon & 1 ? 256u : 0u) |
                                    (words[abi::vertex_shading] ? 512u : 0u);
            std::vector<std::uint32_t> indices(count), colours(count * 3), uv(count * 2), baked(count);
            for (unsigned i = 0; i < count; ++i) {
                indices[i] = (i * 64 / count + polygon * 7) % 64;
                for (unsigned k = 0; k < 3; ++k)
                    colours[3*i+k] = std::bit_cast<std::uint32_t>(float(next() % 256));
                uv[2*i] = std::bit_cast<std::uint32_t>(float(next() % 1024) / 1024.f);
                uv[2*i+1] = std::bit_cast<std::uint32_t>(float(next() % 1024) / 1024.f);
                baked[i] = std::bit_cast<std::uint32_t>(.5f);
            }
            words[at + abi::indices] = append(words, indices);
            words[at + abi::normal_indices] = append(words, indices);
            words[at + abi::colours] = append(words, colours);
            words[at + abi::uv] = append(words, uv);
            words[at + abi::baked] = append(words, baked);
            words[at + abi::output] = unsigned(words.size());
            words.resize(words.size() + abi::capacity * 8);
            words[at + abi::output_indices] = unsigned(words.size());
            words.resize(words.size() + (abi::capacity - 2) * 3);
        }
        sources.push_back(std::move(words));
    }
    // The first polygon crosses left, then fails the second active (top)
    // screen pass. The following visible polygon must not consume its scratch.
    const unsigned failed_screen_model = unsigned(sources.size());
    {
        auto words = seed;
        const auto number = [&](unsigned at) { return std::bit_cast<float>(words[at]); };
        const float left = number(abi::left), top = number(abi::top);
        const float width = number(abi::right) - left, height = number(abi::bottom) - top;
        words[abi::vertices] = 6;
        words[abi::normals] = 0;
        words[abi::polygons] = 2;
        words[abi::native_inputs] = words[abi::model_flags] = words[abi::light_enabled] = 0;
        words[abi::cache] = words[abi::refresh_cache] = words[abi::vertex_shading] = 0;
        words[abi::screen_input] = words[abi::identity] = 1;
        words[abi::fixed] = 0;
        words[abi::clip_mask] = 15;
        const std::array<float, 18> coordinates{
            left - width*.25f, top - height*.25f, 1.f,
            left + width*.25f, top - height*.25f, 1.f,
            left + width*.25f, top - height*.125f, 1.f,
            left + width*.25f, top + height*.25f, 1.f,
            left + width*.75f, top + height*.25f, 1.f,
            left + width*.25f, top + height*.75f, 1.f};
        std::vector<std::uint32_t> positions;
        for (float value : coordinates)
            positions.push_back(std::bit_cast<std::uint32_t>(value));
        words[abi::position_offset] = append(words, positions);
        words[abi::camera_offset] = append(words, positions);
        words[abi::factor_offset] = append(words, std::vector<std::uint32_t>(6));
        const auto table = unsigned(words.size());
        words[abi::polygon_offset] = table;
        words.resize(words.size() + 2 * abi::polygon_words);
        for (unsigned polygon = 0; polygon < 2; ++polygon) {
            const auto at = table + polygon * abi::polygon_words;
            const std::vector<std::uint32_t> indices{3*polygon, 3*polygon+1, 3*polygon+2};
            words[at + abi::flags] = 256u | 3u;
            words[at + abi::indices] = append(words, indices);
            words[at + abi::normal_indices] = append(words, indices);
            words[at + abi::colours] = append(words,
                std::vector<std::uint32_t>(9, std::bit_cast<std::uint32_t>(127.f)));
            words[at + abi::uv] = append(words, std::vector<std::uint32_t>(6));
            words[at + abi::baked] = append(words, std::vector<std::uint32_t>(3));
            words[at + abi::output] = unsigned(words.size());
            words.resize(words.size() + abi::capacity * 8);
            words[at + abi::output_indices] = unsigned(words.size());
            words.resize(words.size() + (abi::capacity - 2) * 3);
        }
        sources.push_back(std::move(words));
    }
    // End a partial small-polygon workgroup with a known visible polygon, so
    // truncating the rounded-up dispatch cannot hide behind culled tail tasks.
    sources.push_back(sources.front());
    abi::BatchWork layout;
    for (const auto &words : sources)
        layout.append(words, 0);
    if (layout.passes[2].size() % 32 == 0)
        sources.push_back(sources.front());
    auto serial = sources;
    for (unsigned i = 0; i < serial.size(); ++i) {
        renderer.compute_native_alpha_output(serial[i], false);
        if (i < branches.size()) {
            const auto at = serial[i][abi::polygon_offset];
            require(serial[i][at + abi::output_count] >= 3 &&
                        serial[i][at + abi::draw_flags] == branches[i][1] &&
                        serial[i][at + abi::varying] == branches[i][2],
                    "Parallel branch fixture did not exercise its stated branch");
        }
    }
    const auto failed_table = serial[failed_screen_model][abi::polygon_offset];
    require(serial[failed_screen_model][failed_table + abi::output_count] == 0 &&
                serial[failed_screen_model][failed_table + abi::polygon_words + abi::output_count] >= 3,
            "Failed even screen pass did not precede a visible polygon");
    auto parallel = sources;
    const auto before = renderer.native_alpha_parallel_counters_for_test();
    renderer.compute_native_alpha_parallel_for_test(parallel);
    const auto after = renderer.native_alpha_parallel_counters_for_test();
    for (unsigned i = 0; i < sources.size(); ++i) {
        require(serial[i][abi::status] == parallel[i][abi::status],
                "Parallel mixed batch changed a serial refusal");
        if (!serial[i][abi::status])
            renderer.compare_native_alpha_draw_words(sources[i], serial[i], parallel[i]);
    }
    for (unsigned pass = 0; pass < 4; ++pass)
        require(after[pass] == before[pass] + 1, "Mixed batch did not dispatch each dense table once");
    const auto used = after[4] - before[4];
    const auto launched = after[5] - before[5];
    require(used > 32 && launched > used && launched - used <= 4 * 31 &&
                after[6] == before[6] + 2,
            "Parallel witness missed dense lanes, a partial group or a required pass barrier");
    std::vector<std::vector<std::uint32_t>> compact;
    for (const auto &source : sources)
        compact.push_back(compact_native_alpha_fixture(source));
    auto compact_serial = compact;
    for (unsigned i = 0; i < compact.size(); ++i) {
        renderer.compute_native_alpha_output(compact_serial[i], false);
        const auto &before = serial[i];
        const auto &after = compact_serial[i];
        require(before[abi::status] == after[abi::status], "Compact packet changed serial refusal");
        for (unsigned polygon = 0; polygon < before[abi::polygons]; ++polygon) {
            const auto old_at = before[abi::polygon_offset] + polygon * abi::polygon_words;
            const auto new_at = after[abi::polygon_offset] + polygon * abi::polygon_words;
            require(std::equal(before.begin() + old_at + abi::output_count,
                               before.begin() + old_at + abi::output_count + 4,
                               after.begin() + new_at + abi::output_count),
                    "Compact serial packet changed draw metadata");
            const auto count = before[old_at + abi::output_count];
            require(std::equal(before.begin() + before[old_at + abi::output],
                               before.begin() + before[old_at + abi::output] + 8 * count,
                               after.begin() + after[new_at + abi::output]),
                    "Compact serial packet changed a consumed vertex word");
        }
    }
    const auto reuse_before = renderer.native_alpha_arena_counters_for_test()[1];
    for (bool dirty : {false, true}) {
        auto result = compact;
        renderer.compute_native_alpha_parallel_for_test(result, dirty);
        for (unsigned i = 0; i < compact.size(); ++i) {
            renderer.compare_native_alpha_draw_words(compact[i], compact_serial[i], result[i]);
            const auto first = compact[i][abi::record_offset];
            if (dirty)
                require(std::all_of(result[i].begin() + first,
                                    result[i].begin() + first + abi::capacity * 8,
                                    [](auto word) { return word == 0xa5a5a5a5u; }),
                        "Parallel compact packet touched or uploaded GPU-only record scratch");
        }
        require(renderer.native_alpha_upload_regions_.size() == compact.size() + 1,
                "Compact packet upload did not retain one copy region per input");
        for (unsigned i = 0; i < compact.size(); ++i)
            require(renderer.native_alpha_upload_regions_[i].size == compact[i].size() * 4,
                    "GPU-only output words were uploaded");
    }
    require(renderer.native_alpha_arena_counters_for_test()[1] >= reuse_before + 2,
            "Dirty arena witness did not reuse its completed generation");
    {
        auto aliased = compact.front();
        aliased[aliased[abi::polygon_offset] + abi::output] = aliased[abi::position_offset];
        bool refused = false;
        try {
            abi::validate_words(aliased);
        } catch (const std::invalid_argument &) {
            refused = true;
        }
        require(refused, "Compact validator admitted an output overlapping uploaded input");
    }
    std::puts(
        "Native alpha compact: input-only uploads; dirty reused arena; serial draw-word equality");
    std::puts("Native alpha parallel: serial consumed-word equality; 12 branches; mixed 1/33/65/129 polygon batches; both clip capacities; failed even screen pass; dense lanes and partial groups");
}

void check_native_alpha_spirv(const std::uint32_t *words, std::size_t size,
                              bool requires_quotient = true) {
    require(size >= 5 && words[0] == 0x07230203, "Native alpha SPIR-V header missing");
    std::set<std::uint32_t> entries, decorated, arithmetic;
    std::set<std::array<std::uint32_t, 3>> modes;
    unsigned divisions = 0;
    for (std::size_t i = 5; i < size;) {
        const unsigned length = words[i] >> 16, op = words[i] & 65535;
        require(length && length <= size - i, "Native alpha SPIR-V instruction truncated");
        if (op == 15) {
            require(length >= 4 && words[i + 1] == 5, "Native alpha requires a compute entry");
            entries.insert(words[i + 2]);
        }
        if (op == 16) {
            require(length >= 3, "Native alpha SPIR-V execution mode truncated");
            if (words[i + 2] == 4462 || words[i + 2] == 4459 || words[i + 2] == 4461) {
                require(length == 4, "Native alpha float-control mode malformed");
                modes.insert({words[i + 1], words[i + 2], words[i + 3]});
            }
        }
        if (op == 71) {
            require(length >= 3, "Native alpha SPIR-V decoration truncated");
            require(words[i + 2] != 0,
                    "Native alpha cannot use RelaxedPrecision with its float controls");
            if (words[i + 2] == 42)
                decorated.insert(words[i + 1]);
        }
        if (op == 129 || op == 131 || op == 133 || op == 142) {
            require(length >= 5, "Native alpha float arithmetic malformed");
            arithmetic.insert(words[i + 2]);
        }
        if (op == 136 || (op >= 143 && op <= 148))
            require(false, "Native alpha must use ordered scalar arithmetic and integer division");
        if (op == 134 || op == 137)
            ++divisions; // Integer quotient/remainder.
        if (op == 12) {
            require(length >= 5, "Native alpha extended instruction truncated");
            require(words[i + 4] != 50 && words[i + 4] != 31 && words[i + 4] != 32 &&
                        words[i + 4] != 66 && words[i + 4] != 69,
                    "Native alpha must not use Fma, Sqrt, InverseSqrt, Length or Normalize");
        }
        i += length;
    }
    require(!entries.empty() && !arithmetic.empty() && (!requires_quotient || divisions),
            "Native alpha SPIR-V contract did not inspect its arithmetic");
    for (auto entry : entries)
        for (auto mode : {4459u, 4461u, 4462u})
            for (auto width : {32u, 64u})
                require(modes.count({entry, mode, width}) != 0,
                        "Native alpha SPIR-V lost RTE/denorm/signed-zero controls");
    for (auto id : arithmetic)
        require(decorated.count(id) != 0, "Native alpha arithmetic lost NoContraction");
}

void check_native_alpha_contract() {
    for (const auto &module : {
             std::pair{native_alpha_init_comp_spv, sizeof(native_alpha_init_comp_spv) / 4},
             std::pair{native_alpha_elements_comp_spv, sizeof(native_alpha_elements_comp_spv) / 4},
             std::pair{native_alpha_small_comp_spv, sizeof(native_alpha_small_comp_spv) / 4},
             std::pair{native_alpha_large_comp_spv, sizeof(native_alpha_large_comp_spv) / 4}}) {
        bool full_wave = false;
        for (std::size_t i = 5; i < module.second; i += module.first[i] >> 16)
            if ((module.first[i] & 65535) == 16 && (module.first[i] >> 16) == 6 &&
                module.first[i + 2] == 17)
                full_wave = module.first[i + 3] == 32 && module.first[i + 4] == 1 &&
                            module.first[i + 5] == 1;
        require(full_wave, "Parallel alpha SPIR-V lost its 32-lane workgroup");
    }
    for (const auto &module : {std::pair{native_alpha_comp_spv, sizeof(native_alpha_comp_spv) / 4},
                               std::pair{native_alpha_math_check_comp_spv,
                                         sizeof(native_alpha_math_check_comp_spv) / 4},
                               std::pair{native_alpha_init_comp_spv, sizeof(native_alpha_init_comp_spv) / 4},
                               std::pair{native_alpha_elements_comp_spv, sizeof(native_alpha_elements_comp_spv) / 4},
                               std::pair{native_alpha_small_comp_spv, sizeof(native_alpha_small_comp_spv) / 4},
                               std::pair{native_alpha_large_comp_spv, sizeof(native_alpha_large_comp_spv) / 4}}) {
        // Init uses exact square-root arithmetic, not the unsigned quotient routine.
        const bool requires_quotient = module.first != native_alpha_init_comp_spv;
        check_native_alpha_spirv(module.first, module.second, requires_quotient);
        std::vector<std::uint32_t> mutation(module.first, module.first + module.second);
        std::set<std::uint32_t> arithmetic_results;
        for (std::size_t i = 5; i < mutation.size(); i += mutation[i] >> 16) {
            const auto op = mutation[i] & 65535;
            if (op == 129 || op == 131 || op == 133 || op == 142)
                arithmetic_results.insert(mutation[i + 2]);
        }
        bool changed = false;
        for (std::size_t i = 5; i < mutation.size(); i += mutation[i] >> 16) {
            if ((mutation[i] & 65535) == 71 && mutation[i + 2] == 42 &&
                arithmetic_results.count(mutation[i + 1])) {
                // Erase the annotation; OpNop is only legal inside a function block.
                mutation.erase(mutation.begin() + i, mutation.begin() + i + 3);
                changed = true;
                break;
            }
        }
        require(changed, "Native alpha negative control missed NoContraction");
        bool rejected = false;
        try {
            check_native_alpha_spirv(mutation.data(), mutation.size(), requires_quotient);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        require(rejected, "Native alpha SPIR-V accepted a removed NoContraction decoration");
        mutation.assign(module.first, module.first + module.second);
        changed = false;
        for (std::size_t i = 5; i < mutation.size(); i += mutation[i] >> 16) {
            if ((mutation[i] & 65535) == 16 && (mutation[i] >> 16) == 4 &&
                mutation[i + 2] == 4462 && mutation[i + 3] == 32) {
                mutation.erase(mutation.begin() + i, mutation.begin() + i + 4);
                changed = true;
                break;
            }
        }
        require(changed, "Native alpha negative control missed RTE32");
        rejected = false;
        try {
            check_native_alpha_spirv(mutation.data(), mutation.size(), requires_quotient);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        require(rejected, "Native alpha SPIR-V accepted a removed RTE32 mode");
        mutation.assign(module.first, module.first + module.second);
        std::uint32_t float32 = 0, target = 0;
        std::size_t annotation = 0;
        for (std::size_t i = 5; i < mutation.size(); i += mutation[i] >> 16) {
            const unsigned length = mutation[i] >> 16, op = mutation[i] & 65535;
            if (op == 22 && length == 3 && mutation[i + 2] == 32)
                float32 = mutation[i + 1];
            if (op == 71 && !annotation)
                annotation = i;
            if (op == 124 && length == 4 && mutation[i + 1] == float32)
                target = mutation[i + 2];
        }
        require(target && annotation, "Native alpha negative control missed a float32 bitcast");
        // Keep every NoContraction decoration. RelaxedPrecision is a separate loophole:
        // float-control execution modes do not apply to relaxed values.
        mutation.insert(mutation.begin() + annotation, {0x00030047u, target, 0u});
        rejected = false;
        try {
            check_native_alpha_spirv(mutation.data(), mutation.size(), requires_quotient);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        require(rejected, "Native alpha SPIR-V accepted an added RelaxedPrecision decoration");
    }
    std::puts("Native alpha SPIR-V: RTE32/64, denorm/signed zero preservation; all arithmetic "
              "NoContraction, no RelaxedPrecision; integer divide/sqrt");
}

bool native_alpha_ranges_disjoint(const mw34::vkscene::NativeAlphaOutput &a,
                                  const mw34::vkscene::NativeAlphaOutput &b) {
    if (a.buffer != b.buffer)
        return true;
    return a.buffer_offset <= b.buffer_offset ? a.size <= b.buffer_offset - a.buffer_offset
                                             : b.size <= a.buffer_offset - b.buffer_offset;
}

void check_native_alpha_lifetime(const std::vector<uint32_t> &input) {
    namespace abi = cc::geometry::alpha;
    namespace vk = mw34::vkscene;
    std::array<std::vector<uint8_t>, 2> pixels;
    for (unsigned overlap = 0; overlap < 2; ++overlap) {
        auto renderer = std::make_unique<vk::Renderer>(
            vk::Renderer::ColorTarget::rgba8, vk::Renderer::WindowSurface{},
            vk::Renderer::Quality{1, 1, 1, false}, true, mw34::sun::Settings{}, true,
            cc_mw3_re::RendererBridgeConfig::from_diagnostic_env(false, false));
        renderer->set_scene_overlap(bool(overlap));
        auto words = input;
        auto first = vk::Renderer::queue_native_alpha_output(words);
        require(bool(first) && !first->buffer,
                "Native alpha lifetime enqueue performed renderer work");
        auto changed = input;
        const auto p = changed[abi::polygon_offset];
        for (unsigned i = 0; i < 9; ++i)
            changed[changed[p + abi::colours] + i] = std::bit_cast<uint32_t>(i % 3 ? 16.f : 240.f);
        for (unsigned i = 0; i < 3; ++i) {
            const auto at = changed[abi::position_offset] + 3 * i;
            changed[at] = std::bit_cast<uint32_t>(std::bit_cast<float>(changed[at]) + .75f);
        }
        auto second = vk::Renderer::queue_native_alpha_output(changed);
        require(bool(second) && !second->buffer,
                "Native alpha second enqueue performed renderer work");
        const std::weak_ptr<vk::NativeAlphaOutput> first_weak = first;
        for (unsigned scene_index = 0; scene_index < 18; ++scene_index) {
            // Resize between native sorting and emission, then continue flushing
            // across more slots than the overlap ring contains.
            const unsigned extent = scene_index < 8 ? 256u : 384u;
            vk::Scene scene{};
            scene.width = scene.height = extent;
            scene.has_depth = true;
            scene.clears.push_back({3, {0, 0, 1, 1}, 0, {{{0, 0}, {extent, extent}}}});
            scene.order.push_back({true, 0});
            for (unsigned layer = 0; layer < 64; ++layer) {
                vk::Draw draw{};
                draw.native_alpha = (layer + scene_index) % 2 ? first : second;
                draw.native_alpha_vertex_offset = VkDeviceSize(words[p + abi::output]) * 4;
                draw.native_alpha_index_offset = VkDeviceSize(words[p + abi::output_indices]) * 4;
                draw.native_alpha_canvas = {0, 0, 32, 32};
                draw.count = (words[p + abi::output_count] - 2) * 3;
                draw.texture = -1;
                draw.key = {1, 5, 6, 0, 8, 0, 1};
                draw.push.target[0] = draw.push.target[1] = float(extent);
                draw.push.mode[0] = draw.push.mode[1] = draw.push.mode[2] = 2;
                draw.scissor = {{0, 0}, {extent, extent}};
                scene.order.push_back({false, unsigned(scene.draws.size())});
                scene.draws.push_back(std::move(draw));
            }
            renderer->render(scene, false, false);
            require(first->device_local && second->device_local && native_alpha_ranges_disjoint(*first, *second),
                    "Native alpha queued output allocations alias or are not device local");
        }
        first.reset();
        second.reset();
        require(!first_weak.expired(), "Native alpha scene slot released its pending output");
        unsigned width{}, height{};
        renderer->capture_fullres_bgra(pixels[overlap], width, height);
        require(width == 384 && height == 384 && !pixels[overlap].empty(),
                "Native alpha resized output was not captured");
        require(first_weak.expired(), "Native alpha finished scene slot retained an output");
        require(renderer->native_alpha_registration_count_for_test() == 0,
                "Native alpha retired outputs accumulated in the teardown registry");
        if (!overlap)
            require(renderer->overlapped_scenes() == 0, "Native alpha overlap-off did overlap");
        else
            require(renderer->overlapped_scenes() > 0, "Native alpha overlap-on was not exercised");
        auto discarded_words = input;
        auto discarded = renderer->compute_native_alpha_output(discarded_words);
        require(bool(discarded) && discarded->device_local,
                "Native alpha discard fixture has no device-local output");
        std::thread producer([owned = std::move(discarded)]() mutable { owned.reset(); });
        producer.join();
        require(renderer->pending_native_alpha_retirements_for_test() != 0,
                "Native alpha producer discard bypassed serialized retirement");
        renderer->settle();
        require(renderer->pending_native_alpha_retirements_for_test() == 0,
                "Native alpha serialized retirement did not drain");
        auto teardown_words = input;
        auto outstanding = renderer->compute_native_alpha_output(teardown_words);
        require(bool(outstanding) && outstanding->buffer,
                "Native alpha teardown fixture has no lease");
        renderer.reset();
        require(!outstanding->buffer && !outstanding->release,
                "Native alpha teardown left a live device handle in a deferred output");
    }
    require(pixels[0] == pixels[1], "Native alpha overlap/resize changed output pixels");
    std::puts("Native alpha lifetime: disjoint leased ranges; sort/18 flushes; overlap off/on; resize; "
              "producer discard; teardown passed");
}

// A world and the later status preview must remain in the same scene sequence
// irrespective of the number of alpha models. The old producer drain/flush
// ages ShadowAnchor once per model and changes both receivers' shadow maps.
void check_native_alpha_batch(const std::vector<uint32_t> &input) {
    namespace abi = cc::geometry::alpha;
    namespace vk = mw34::vkscene;
    vk::Renderer renderer(vk::Renderer::ColorTarget::rgba8, vk::Renderer::WindowSurface{},
                          vk::Renderer::Quality{1, 1, 1, false}, true, mw34::sun::Settings{}, true,
                          cc_mw3_re::RendererBridgeConfig::from_diagnostic_env(false, false));
    auto first = vk::Renderer::queue_native_alpha_output(input);
    auto changed = input;
    const auto p = changed[abi::polygon_offset];
    for (unsigned i = 0; i < 9; ++i)
        changed[changed[p + abi::colours] + i] = std::bit_cast<uint32_t>(64.f);
    for (unsigned i = 0; i < 3; ++i) {
        const auto at = changed[abi::position_offset] + 3 * i;
        changed[at] = std::bit_cast<uint32_t>(std::bit_cast<float>(changed[at]) + .75f);
    }
    auto second = vk::Renderer::queue_native_alpha_output(changed);
    require(!first->buffer && !second->buffer, "Alpha enqueue performed renderer work");
    vk::Scene scene;
    scene.width = scene.height = 32;
    for (const auto &output : {first, second}) {
        vk::Draw draw{};
        draw.native_alpha = output;
        draw.texture = -1;
        draw.native_alpha_vertex_offset = VkDeviceSize(input[p + abi::output]) * 4;
        draw.native_alpha_index_offset = VkDeviceSize(input[p + abi::output_indices]) * 4;
        draw.native_alpha_canvas = {0, 0, 32, 32};
        draw.count = (input[p + abi::output_count] - 2) * 3;
        draw.key = {1, 5, 6, 1, 7, 0, 1, 0};
        draw.push.target[0] = draw.push.target[1] = 32;
        draw.push.mode[0] = draw.push.mode[1] = draw.push.mode[2] = 2;
        draw.scissor = {{0, 0}, {32, 32}};
        scene.order.push_back({false, unsigned(scene.draws.size())});
        scene.draws.push_back(draw);
    }
    // Readback is confined to this oracle. Production packets retain their
    // outputs on the device; compare their combined image to ordinary TL draws.
    require(renderer.compute_native_alpha(changed), "Batch reference arithmetic unavailable");
    vk::Scene reference;
    reference.width = reference.height = 32;
    for (const auto *words : std::array<const std::vector<uint32_t> *, 2>{&input, &changed}) {
        const auto count = (*words)[p + abi::output_count];
        require(count == 3, "Batch fixture expects an uncut triangle");
        auto draw = scene.draws[reference.draws.size()];
        draw.native_alpha.reset();
        draw.first = unsigned(reference.vertices.size() / 32);
        draw.count = count;
        const auto at = reference.vertices.size();
        reference.vertices.resize(at + count * 32);
        std::memcpy(reference.vertices.data() + at, words->data() + (*words)[p + abi::output],
                    count * 32);
        reference.order.push_back({false, unsigned(reference.draws.size())});
        reference.draws.push_back(draw);
    }
    renderer.render(reference, false, false);
    std::vector<uint8_t> expected, actual;
    unsigned width{}, height{};
    renderer.capture_fullres_bgra(expected, width, height);
    const auto before = renderer.native_alpha_counters();
    const auto resources_before = renderer.native_alpha_arena_counters_for_test();
    renderer.render(scene, false, false);
    const auto after = renderer.native_alpha_counters();
    if (after[0] != before[0] || after[1] != before[1])
        std::fprintf(stderr, "Alpha batch regression: fence_waits=%llu host_readbacks=%llu\n",
                     (unsigned long long)(after[0] - before[0]),
                     (unsigned long long)(after[1] - before[1]));
    require(after[0] == before[0] && after[1] == before[1], "Alpha batch waited or read back");
    require(after[2] == before[2] + 2 && after[3] == before[3] + 1 && after[4] == before[4] + 1,
            "Two alpha models did not share one existing scene submission");
    require(first->device_local && second->device_local && native_alpha_ranges_disjoint(*first, *second),
            "Batched alpha outputs share mutable storage");
    require(first->arena && first->arena == second->arena && !first->release && !second->release,
            "Alpha models did not share one arena without per-model release callbacks");
    const auto batch_resources = renderer.native_alpha_arena_counters_for_test();
    abi::BatchWork expected_work;
    expected_work.append(first->input, 0);
    expected_work.append(second->input, 0);
    const auto expected_dispatches = std::count_if(
        expected_work.passes.begin(), expected_work.passes.end(),
        [](const auto &pass) { return !pass.empty(); });
    require(batch_resources[0] <= resources_before[0] + 1 &&
                batch_resources[3] == resources_before[3] + 1 &&
                batch_resources[4] == resources_before[4] + 1 &&
                batch_resources[5] == resources_before[5] + expected_dispatches,
            "Two alpha models did not use one arena, copy and upload barrier");
    renderer.capture_fullres_bgra(actual, width, height);
    require(expected == actual, "Batched alpha commands changed the native combined image");
    std::puts("Native alpha batch: two owned models, one scene, zero waits/readbacks; no world/HUD "
              "split");
}

// Keep an old native draw alive across ring wraps and arena growth. Then release
// every lease and prove steady-state reuse, rather than only testing allocation.
void check_native_alpha_arena_reuse(const std::vector<uint32_t> &input) {
    check_native_alpha_zoom_overlap(input);
    namespace abi = cc::geometry::alpha;
    namespace vk = mw34::vkscene;
    const auto p = input[abi::polygon_offset];
    require(input[p + abi::output_count] == 3, "Arena fixture requires an uncut triangle");
    for (unsigned overlap = 0; overlap < 2; ++overlap) {
        auto renderer = std::make_unique<vk::Renderer>(
            vk::Renderer::ColorTarget::rgba8, vk::Renderer::WindowSurface{},
            vk::Renderer::Quality{1, 1, 1, false}, true, mw34::sun::Settings{}, true,
            cc_mw3_re::RendererBridgeConfig::from_diagnostic_env(false, false));
        renderer->set_scene_overlap(bool(overlap));
        const auto scene_for = [&](const std::shared_ptr<vk::NativeAlphaOutput> &output) {
            vk::Scene scene;
            scene.width = scene.height = 384;
            scene.has_depth = true;
            scene.clears.push_back({3, {0, 0, 1, 1}, 0, {{{0, 0}, {384, 384}}}});
            scene.order.push_back({true, 0});
            for (unsigned layer = 0; layer < 64; ++layer) {
                vk::Draw draw{};
                draw.native_alpha = output;
                draw.native_alpha_vertex_offset = VkDeviceSize(input[p + abi::output]) * 4;
                draw.native_alpha_index_offset = VkDeviceSize(input[p + abi::output_indices]) * 4;
                draw.native_alpha_canvas = {0, 0, 32, 32};
                draw.texture = -1;
                draw.count = 3;
                draw.key = {1, 5, 6, 0, 8, 0, 1};
                draw.push.target[0] = draw.push.target[1] = 384;
                draw.push.mode[0] = draw.push.mode[1] = draw.push.mode[2] = 2;
                draw.scissor = {{0, 0}, {384, 384}};
                if (!output) {
                    draw.first = unsigned(scene.vertices.size() / 32);
                    const auto at = scene.vertices.size();
                    scene.vertices.resize(at + 3 * 32);
                    std::array<platform::TLVertex, 3> native;
                    std::memcpy(native.data(), input.data() + input[p + abi::output], 3 * 32);
                    for (auto &vertex : native) {
                        vertex.sx = (vertex.sx * 384.f) / 32.f;
                        vertex.sy = (vertex.sy * 384.f) / 32.f;
                    }
                    std::memcpy(scene.vertices.data() + at, native.data(), 3 * 32);
                }
                scene.order.push_back({false, unsigned(scene.draws.size())});
                scene.draws.push_back(std::move(draw));
            }
            return scene;
        };
        auto reference = scene_for({});
        renderer->render(reference, false, false);
        std::vector<uint8_t> expected, actual;
        unsigned width{}, height{};
        renderer->capture_fullres_bgra(expected, width, height);
        bool visible = false;
        for (std::size_t i = 0; i + 3 < expected.size(); i += 4)
            visible = visible || expected[i] || expected[i + 1] || expected[i + 2];
        require(visible, "Arena fixture has no visible native reference pixels");
        auto original = vk::Renderer::queue_native_alpha_output(input);
        auto original_scene = scene_for(original);
        const auto before = renderer->native_alpha_counters();
        renderer->render(original_scene, false, false);
        require(original->arena && !original->release, "Arena fixture has a per-model release");
        const auto memory = renderer->native_alpha_arena_memory();
        require(original->arena->allocated_bytes >= 2 * original->arena->capacity &&
                    memory[0] >= original->arena->allocated_bytes && memory[1] >= memory[0] &&
                    memory[2] >= original->arena->allocated_bytes && memory[2] <= memory[0],
                "Arena memory accounting omitted its upload/output ranges or scene slots");
        renderer->capture_fullres_bgra(actual, width, height);
        require(actual == expected, "Arena initial image differs from its native canvas reference");
        renderer->render(original_scene, false, false);
        for (unsigned i = 0; i < 2 * vk::Renderer::scene_slot_count() + 2; ++i) {
            auto changed = input;
            for (unsigned j = 0; j < 9; ++j)
                changed[changed[p + abi::colours] + j] = std::bit_cast<uint32_t>(j % 3 ? 220.f : 8.f);
            // Unreferenced trailing words grow the arena without changing the
            // arithmetic ABI or the original packet's independent pixel oracle.
            if (i == 7)
                changed.resize(changed.size() + 131072, 0);
            auto next = vk::Renderer::queue_native_alpha_output(changed);
            auto scene = scene_for(next);
            renderer->render(scene, false, false);
            require(next->arena != original->arena && native_alpha_ranges_disjoint(*original, *next),
                    "Arena generation overwritten while an older packet is still retained");
        }
        const auto pressured = renderer->native_alpha_arena_counters_for_test();
        require(pressured[2] != 0, "Arena retained-generation detach was not exercised");
        if (overlap)
            require(renderer->overlapped_scenes() != 0, "Arena witness did not exercise in-flight overlap");
        renderer->render(original_scene, false, false);
        renderer->capture_fullres_bgra(actual, width, height);
        require(actual == expected, "Arena pressure changed pixels of a retained native packet");
        original_scene = {};
        original.reset();
        renderer->settle();
        std::array<std::uint64_t, 7> warmed{};
        for (unsigned i = 0; i < 24; ++i) {
            {
                auto next = vk::Renderer::queue_native_alpha_output(input);
                auto scene = scene_for(next);
                renderer->render(scene, false, false);
                require(!next->release, "Arena reuse restored a per-model retirement callback");
            }
            if (i == 11)
                warmed = renderer->native_alpha_arena_counters_for_test();
        }
        const auto reused = renderer->native_alpha_arena_counters_for_test();
        require(reused[0] == warmed[0] && reused[1] >= warmed[1] + 12,
                "Finished unleased scene-slot arenas were not reused across frames");
        renderer->settle();
        const auto retired = renderer->native_alpha_arena_counters_for_test();
        require(retired[6] != 0 && retired[0] - retired[6] <= vk::Renderer::scene_slot_count(),
                "Unleased old arena generations were not reclaimed by the renderer");
        const auto after = renderer->native_alpha_counters();
        require(before[0] == after[0] && before[1] == after[1],
                "Arena reuse added an alpha wait or host readback");
        auto outstanding = vk::Renderer::queue_native_alpha_output(input);
        {
            auto scene = scene_for(outstanding);
            renderer->render(scene, false, false);
        }
        renderer.reset();
        require(!outstanding->buffer && !outstanding->arena && !outstanding->release,
                "Arena teardown left a live generation in a retained draw");
    }
    std::puts("Native alpha arena: disjoint regions; retained/in-flight ring wraps; growth; "
              "native pixels; unleased reuse; teardown passed");
}

namespace {
platform::DrawnCamera temporal_camera_fixture(unsigned role, std::array<float, 3> eye,
                                              float yaw_rad, int canvas_w, int canvas_h,
                                              platform::ProducerRect camera_rect);
}


// Atmosphere routing must consume device TL with the same haze shader as native TL.
void check_native_alpha_atmosphere(const std::vector<uint32_t> &input) {
    namespace abi = cc::geometry::alpha;
    namespace vk = mw34::vkscene;
    mw34::sun::Settings settings{};
    settings.enabled = true;
    settings.sky_shading = true;
    settings.haze_active = settings.haze_manual = true;
    settings.haze_color = {.2f, .5f, .8f};
    settings.anti_haze = .5f;
    vk::Renderer renderer(vk::Renderer::ColorTarget::rgba8, {}, {2, 1, 16, false}, true, settings,
                          true, cc_mw3_re::RendererBridgeConfig::from_diagnostic_env(false, false));
    auto words = input;
    words[abi::native_inputs] = 1;
    words[abi::needs] = 1;
    for (unsigned i = 0; i < words[abi::vertices]; ++i)
        words[words[abi::factor_offset] + i] = std::bit_cast<uint32_t>(.65f);
    require(renderer.compute_native_alpha(words), "Atmosphere alpha witness compute refused");
    const auto p = words[abi::polygon_offset];
    require(words[p + abi::output_count] == 3, "Atmosphere alpha witness needs an uncut triangle");
    std::array<std::vector<uint8_t>, 2> images;
    for (unsigned route = 0; route < 2; ++route) {
        vk::Scene scene{};
        scene.width = 96;
        scene.height = 80;
        scene.has_depth = true;
        scene.clears.push_back({3, {0, 0, 1, 1}, 0, {{{0, 0}, {96, 80}}}});
        scene.order.push_back({true, 0});
        const platform::TLVertex anchor[3]{{-10, -10, .01f, 1, 0xffffffffu, 0, 0, 0},
                                           {-9, -10, .01f, 1, 0xffffffffu, 0, 0, 0},
                                           {-10, -9, .01f, 1, 0xffffffffu, 0, 0, 0}};
        scene.vertices.resize(sizeof(anchor));
        std::memcpy(scene.vertices.data(), anchor, sizeof(anchor));
        auto view = std::make_shared<mw34::sun::Tl>();
        view->camera_world = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        view->projection = {.1f, 96, 80, 48, 40, 2000};
        vk::Draw base{};
        base.texture = -1;
        base.count = 3;
        base.sun_tl = view;
        base.key = {0, 5, 6, 1, 7, 0, 1, 0};
        base.push.target[0] = 96;
        base.push.target[1] = 80;
        base.push.mode[0] = base.push.mode[1] = base.push.mode[2] = 2;
        base.scissor = {{0, 0}, {96, 80}};
        scene.draws.push_back(base);
        scene.order.push_back({false, 0});
        auto alpha = base;
        alpha.sun_tl.reset();
        alpha.key.blend = 1;
        alpha.push.mode[0] |= 16;
        alpha.push.fog[0] = alpha.push.fog[1] = alpha.push.fog[2] = .8f;
        if (route) {
            alpha.native_alpha = vk::Renderer::queue_native_alpha_output(words);
            alpha.native_alpha_vertex_offset = VkDeviceSize(words[p + abi::output]) * 4;
            alpha.native_alpha_index_offset = VkDeviceSize(words[p + abi::output_indices]) * 4;
            alpha.native_alpha_canvas = {0, 0, 32, 32};
        } else {
            alpha.first = 3;
            std::array<platform::TLVertex, 3> native;
            std::memcpy(native.data(), words.data() + words[p + abi::output], sizeof(native));
            for (auto &vertex : native) {
                vertex.sx = vertex.sx * 96.f / 32.f;
                vertex.sy = vertex.sy * 80.f / 32.f;
            }
            const auto size = scene.vertices.size();
            scene.vertices.resize(size + sizeof(native));
            std::memcpy(scene.vertices.data() + size, native.data(), sizeof(native));
        }
        scene.draws.push_back(alpha);
        scene.order.push_back({false, 1});
        renderer.render(scene, false, false);
        unsigned width{}, height{};
        renderer.capture_fullres_bgra(images[route], width, height);
        require(width == 192 && height == 80, "Atmosphere alpha witness lost its extent");
    }
    require(images[0] == images[1], "Native alpha campaign haze differs from native TL pixels");
    std::puts("Native alpha atmosphere: exact native TL directional haze at SSAA2/AF16");
}

// A blended GPU packet must mark exactly the native TL footprint as reactive
// while the static surface behind it keeps its depth and motion. The ordinary TL
// buffer deliberately begins with a different, full-screen triangle.
void check_native_alpha_temporal(const std::vector<uint32_t> &input, bool atmosphere = false) {
    namespace abi = cc::geometry::alpha;
    namespace vk = mw34::vkscene;
    const auto p = input[abi::polygon_offset];
    require(input[p + abi::output_count] == 3, "Temporal alpha witness needs an uncut triangle");
    std::array<decltype(std::declval<vk::Renderer &>().temporal_inputs_readback_for_test()), 2>
        planes;
    const auto cam = temporal_camera_fixture(0, {}, 0.f, 32, 32, {0, 0, 32, 32});
    for (unsigned route = 0; route < 2; ++route) {
        auto config = cc_mw3_re::RendererBridgeConfig::from_diagnostic_env(false, false);
        config.temporal_inputs = true;
        mw34::sun::Settings lighting{};
        lighting.enabled = lighting.sky_shading = lighting.haze_active = atmosphere;
        lighting.haze_scale = {.5f, .7f, .9f};
        vk::Renderer renderer(vk::Renderer::ColorTarget::rgba8, {}, {1, 1, 1, false}, true,
                              lighting, true, config);
        vk::Scene scene{};
        scene.width = scene.height = 32;
        scene.has_depth = true;
        scene.clears.push_back({3, {0, 0, 1, 1}, 0, {{{0, 0}, {32, 32}}}});
        scene.order.push_back({true, 0});
        const platform::TLVertex background[3]{{-100, -100, .05f, 1, 0xffffffffu, 0, 0, 0},
                                               {400, -100, .05f, 1, 0xffffffffu, 0, 0, 0},
                                               {-100, 400, .05f, 1, 0xffffffffu, 0, 0, 0}};
        scene.vertices.resize(sizeof(background));
        std::memcpy(scene.vertices.data(), background, sizeof(background));
        vk::Draw base{};
        base.texture = -1;
        base.count = 3;
        base.key = {0, 5, 6, 1, 7, 1, 1, 0};
        base.push.target[0] = base.push.target[1] = 32;
        base.push.mode[0] = base.push.mode[1] = base.push.mode[2] = 2;
        base.scissor = {{0, 0}, {32, 32}};
        base.producer_view = cam.view;
        base.static_scenery = true;
        if (atmosphere) {
            auto view = std::make_shared<mw34::sun::Tl>();
            view->camera_world = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
            view->projection = {.1f, 32, 32, 16, 16, 2000};
            base.sun_tl = view;
        }
        scene.draws.push_back(base);
        scene.order.push_back({false, 0});
        auto alpha = base;
        alpha.static_scenery = false;
        alpha.sun_tl.reset();
        if (atmosphere)
            alpha.push.mode[0] |= 16;
        alpha.key.blend = 1;
        alpha.key.zwrite = 0;
        if (route) {
            auto prefix_words = input;
            for (unsigned i = 0; i < 9; ++i)
                prefix_words[prefix_words[p + abi::colours] + i] = std::bit_cast<uint32_t>(0.f);
            // Ownership ignores RGB. Give this unused packet a different
            // footprint, including seeded output if its polygons are culled,
            // so omitting the visible packet's arena offset must change pixels.
            for (unsigned i = 0; i < prefix_words[abi::vertices]; ++i)
                for (const auto offset : {abi::position_offset, abi::camera_offset}) {
                    const auto at = prefix_words[offset] + 3 * i;
                    prefix_words[at] = std::bit_cast<uint32_t>(
                        std::bit_cast<float>(prefix_words[at]) + 100.f);
                }
            for (unsigned i = 0; i < 3; ++i)
                for (unsigned axis = 0; axis < 2; ++axis) {
                    const auto at = prefix_words[p + abi::output] + 8 * i + axis;
                    prefix_words[at] = std::bit_cast<uint32_t>(
                        std::bit_cast<float>(prefix_words[at]) + 4096.f);
                }
            auto prefix = alpha;
            prefix.native_alpha = vk::Renderer::queue_native_alpha_output(prefix_words);
            prefix.count = 0;
            // Reserve a distinct first packet without emitting a colour/mask
            // draw. The visible packet must exercise a nonzero arena offset.
            scene.draws.push_back(prefix);
            alpha.native_alpha = vk::Renderer::queue_native_alpha_output(input);
            alpha.native_alpha_vertex_offset = VkDeviceSize(input[p + abi::output]) * 4;
            alpha.native_alpha_index_offset = VkDeviceSize(input[p + abi::output_indices]) * 4;
            alpha.native_alpha_canvas = {0, 0, 53, 47};
        } else {
            alpha.first = 3;
            const auto size = scene.vertices.size();
            scene.vertices.resize(size + 3 * 32);
            std::array<platform::TLVertex, 3> native;
            std::memcpy(native.data(), input.data() + input[p + abi::output], 3 * 32);
            for (auto &vertex : native) {
                vertex.sx = vertex.sx * 32.f / 53.f;
                vertex.sy = vertex.sy * 32.f / 47.f;
            }
            std::memcpy(scene.vertices.data() + size, native.data(), 3 * 32);
        }
        const auto alpha_index = unsigned(scene.draws.size());
        scene.draws.push_back(alpha);
        scene.order.push_back({false, alpha_index});
        mw34::temporal::DrawnFrame frame;
        for (unsigned number = 0; number < 2; ++number) {
            frame.begin(42, 1);
            frame.observe(cam);
            renderer.begin_gameplay_world(frame.active());
            renderer.render(scene, false, false);
            if (route)
                require(alpha.native_alpha->buffer_offset != 0,
                        "Temporal arena witness missed the nonzero packet offset");
            renderer.end_gameplay_world();
            renderer.complete_drawn_camera_frame(frame.prepare());
            frame.commit();
        }
        planes[route] = renderer.temporal_inputs_readback_for_test();
        require(planes[route].allocated, "Temporal alpha witness did not allocate planes");
    }
    require(planes[0].owner_mask == planes[1].owner_mask,
            "Native alpha temporal ownership footprint differs from native TL");
    require(planes[0].depth == planes[1].depth && planes[0].motion == planes[1].motion &&
                planes[0].validity == planes[1].validity,
            "Native alpha temporal depth/motion/validity differs from native TL");
    require(planes[0].reactive == planes[1].reactive &&
                planes[0].fsr_reactive == planes[1].fsr_reactive &&
                planes[0].fsr_motion == planes[1].fsr_motion &&
                planes[0].fallback_reason == planes[1].fallback_reason,
            "Native alpha reactive coverage or upscaler inputs differ from native TL");
    const auto unmarked = std::count(planes[0].reactive.begin(), planes[0].reactive.end(), 0);
    require(unmarked > 0 && unmarked < std::ptrdiff_t(planes[0].reactive.size()),
            "Temporal alpha witness lacks both a marked foreground and an unmarked background");
    require(std::count(planes[0].validity.begin(), planes[0].validity.end(), 255) ==
                std::ptrdiff_t(planes[0].validity.size()),
            "Blended packet hid the motion of the static surface behind it");
    std::puts("Native alpha temporal: exact native TL ownership/depth/motion/reactive footprint");
}

// Exercise the raw compute stage against draw_model and the actual native
// draw table, then verify the production source handoff and state continuation.
void check_native_alpha_polygons(SDL_Window *window, sdlfe::RendererBackend backend,
                                 bool omission_check = false, unsigned constant_cache_check = 0,
                                 bool patterned_check = false, bool review_only = false) {
    namespace abi = cc::geometry::alpha;
    const auto saved_model_state = zmod::draw_state();
    const auto saved_draw = zmod::draw_buffers();
    const auto saved_clip = zmod::clip2d();
    const auto saved_camera_clip = zmod::clip3d_buffers();
    const auto saved_lighting = zmod::lighting();
    const auto saved_bake = zmod::bake_state();
    const auto saved_point_light = zvid::point_light();
    const auto saved_list = zmod::light_list();
    const auto saved_frames = zcls::frames();
    zcls::frames() = {};
    const auto saved_clouds = zmod::clouds();
    const auto saved_fog = zmod::fog();
    const auto saved_device_fog = zrndr::device_fog();
    int saved_width{}, saved_height{};
    SDL_GetWindowSize(window, &saved_width, &saved_height);
    const auto saved_calc = zmod::fog_calc();
    const auto saved_table = zmod::draw_table();
    const auto saved_hooks = zmod::draw_hooks();
    const auto saved_projection = zmth::projection();
    const auto saved_stack = zmth::matrix_stack();
    const auto saved_view = zmth::view();
    const auto saved_device = zvid::device_state();
    const auto saved_state = zvid::draw_state();
    const auto saved_buffers = zvid::draw_buffers();
    const auto saved_fixes = zfix::options();
    auto *saved_renderer = zvid::render3d();
    struct Restore {
        std::function<void()> apply;
        ~Restore() { apply(); }
    } restore{[&] {
        zmod::draw_state() = saved_model_state;
        zmod::draw_buffers() = saved_draw;
        zmod::clip2d() = saved_clip;
        zmod::clip3d_buffers() = saved_camera_clip;
        zmod::lighting() = saved_lighting;
        zmod::bake_state() = saved_bake;
        zvid::point_light() = saved_point_light;
        zmod::light_list() = saved_list;
        zcls::frames() = saved_frames;
        zmod::clouds() = saved_clouds;
        zmod::fog() = saved_fog;
        zrndr::device_fog() = saved_device_fog;
        SDL_SetWindowSize(window, saved_width, saved_height);
        SDL_PumpEvents();
        zmod::fog_calc() = saved_calc;
        zmod::draw_table() = saved_table;
        zmod::draw_hooks() = saved_hooks;
        zmth::projection() = saved_projection;
        zmth::matrix_stack() = saved_stack;
        zmth::view() = saved_view;
        zvid::device_state() = saved_device;
        zvid::draw_state() = saved_state;
        zvid::draw_buffers() = saved_buffers;
        zfix::options() = saved_fixes;
        zvid::set_render3d(saved_renderer);
    }};
    sdlfe::CoreCriticalAssets options;
    options.geometry = "partial";
    sdlfe::CoreCriticalQuality quality;
    if (patterned_check) {
        quality.antialiasing = "ssaa2";
        quality.anisotropy = "16";
    }
    auto renderer = make_check_renderer(window, backend, quality, options);
    renderer->set_viewport(0, 0, 32, 32);
    const auto startup = cc_mw3_re::testing::native_alpha_state_for_test(*renderer);
    require(startup.ready && startup.pipelines == std::array<unsigned, 4>{0, 0, 1, 1},
            "Production alpha did not build exactly its two polygon pipelines at startup");
    // What mission loading does: no blended model may make the driver compile in play.
    cc_mw3_re::testing::warm_scene_pipelines_for_test(*renderer);
    const auto warmed = cc_mw3_re::testing::native_alpha_state_for_test(*renderer);
    require(warmed.ready && warmed.scene_pipelines > 0,
            "Mission loading built no pipeline for blended models");
    if (omission_check) {
        // Device capabilities are published by a completed ordinary scene.
        renderer->begin_scene();
        renderer->clear(true, 0, 0, 0);
        renderer->end_scene();
        renderer->drain();
    }
    std::vector<std::uint8_t> texel(patterned_check ? 32 * 32 * 4 : 4);
    for (unsigned i = 0; i < texel.size(); ++i)
        texel[i] = patterned_check ? std::uint8_t((i * 73 + i / 7 * 19) & 255)
                                   : std::uint8_t(i == 3 ? 85 : 255);
    const int handle = renderer->create_texture(patterned_check ? 32 : 1, patterned_check ? 32 : 1,
                                                texel.data(), 0);
    unsigned scenarios = 0;
    for (bool lit : {false, true})
        for (unsigned light_variant : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u})
            for (bool fogged : {false, true})
                for (bool vertex_normals : {false, true})
                    for (bool varying_colour : {false, true})
                        for (unsigned fog_variant : {0u, 1u, 2u, 3u, 4u, 5u})
                            for (unsigned clipping : {0u, 1u, 2u, 3u, 4u, 5u}) {
                                if (review_only &&
                                    !(light_variant == 0 && !lit && !vertex_normals &&
                                      !varying_colour && !clipping &&
                                      (fog_variant == 0 || fog_variant == 5)) &&
                                    light_variant != 7 && light_variant != 8)
                                    continue;
                                if (light_variant == 8 &&
                                    (lit || fogged || !vertex_normals || varying_colour || fog_variant || clipping))
                                    continue;
                                if (patterned_check && (light_variant || fog_variant || clipping))
                                    continue;
                                if (light_variant == 7 && (lit || fogged || vertex_normals || varying_colour || fog_variant || clipping))
                                    continue;
                                if (light_variant && light_variant != 7 && light_variant != 8 && !lit)
                                    continue;
                                if (fog_variant &&
                                    (!fogged || lit || vertex_normals || varying_colour))
                                    continue;
                                if (clipping == 4 &&
                                    (lit || fogged || vertex_normals || varying_colour))
                                    continue;
                                if ((fog_variant == 3 || fog_variant == 5) && clipping)
                                    continue;
                                const bool screen_witness = clipping == 4;
                                const unsigned clip_mask = clipping == 5 ? 0u : 0x3fu;
                                const bool fresh_bake = light_variant == 4 || light_variant == 5;
                                const bool cache = light_variant == 2 || fresh_bake;
                                const bool no_sun = light_variant == 3 || light_variant == 5;
                                if ((omission_check || constant_cache_check) &&
                                    !(lit && light_variant == 4 && fogged && vertex_normals &&
                                      !varying_colour && !fog_variant && !clipping))
                                    continue;
                                const unsigned target_width = patterned_check  ? 3440u
                                                              : screen_witness ? 800u
                                                                               : 32u;
                                const unsigned target_height = patterned_check  ? 1440u
                                                               : screen_witness ? 400u
                                                                                : 32u;
                                const unsigned canvas_width =
                                    light_variant == 6 ? 53u : target_width;
                                const unsigned canvas_height =
                                    light_variant == 6 ? 47u : target_height;
                                SDL_SetWindowSize(window, int(target_width), int(target_height));
                                SDL_PumpEvents();
                                renderer->set_viewport(0, 0, int(canvas_width), int(canvas_height));
                                std::array<float, 9> positions{-1, -1, 2, 1, -1, 2, 0, 1, 2};
                                if (clipping & 1)
                                    positions[2] = .5f;
                                if (clipping & 2)
                                    positions[0] = -5, positions[7] = 4;
                                if (fresh_bake) {
                                    positions[5] = 2.375f;
                                    positions[8] = 3.125f;
                                }
                                if (screen_witness)
                                    positions = {-252.83314514160156f,
                                                 100.f,
                                                 .46239006519317627f,
                                                 200.f,
                                                 200.f,
                                                 .75f,
                                                 679.0020751953125f,
                                                 50.f,
                                                 .9243875741958618f};
                                if (fog_variant == 3) {
                                    positions[0] = std::bit_cast<float>(0x3fa3393eu);
                                    positions[2] = std::bit_cast<float>(0x3fa4573bu);
                                }
                                if (patterned_check)
                                    positions = {-1.1f, 0.f, 2.f,   .31f, .012f,
                                                 2.5f,  .4f, .047f, 4.f};
                                std::array<float, 9> normals{0, 0, -1, 0, -.6f, -.8f, .6f, 0, -.8f};
                                std::array<float, 9> colours;
                                colours.fill(126.5f);
                                if (varying_colour)
                                    colours = {12.5f, 126.5f, 254.5f, 240.5f, 31.5f,
                                               64.5f, 100.5f, 190.5f, 9.5f};
                                std::array<float, 6> uv{0, 0, 1, 0, .5f, 1};
                                std::array<std::uint32_t, 3> indices{0, 1, 2};
                                if (cache)
                                    indices = {2, 1, 0};
                                std::array<std::uint32_t, 3> scratch{};
                                if (light_variant == 2)
                                    scratch = {std::bit_cast<uint32_t>(.625f),
                                               std::bit_cast<uint32_t>(.875f),
                                               std::bit_cast<uint32_t>(.375f)};
                                if (patterned_check)
                                    uv = {-1.75f, .031f, 4.5f, .062f, 1.125f, 1.75f};
                                zvid::D3DTexture texture{handle, 4, 1, 1};
                                zimg::Texture image{};
                                image.flags = 2;
                                zimg::TextureEntry entry{};
                                entry.surface = &texture;
                                entry.image = &image;
                                zmod::Material material{};
                                material.flags = 1;
                                material.alpha = 255;
                                material.texture = &entry;
                                zmod::Polygon polygon{};
                                polygon.flags = 3 | (cache ? 0 : 256) | (vertex_normals ? 512 : 0);
                                if (constant_cache_check == 2)
                                    polygon.flags |= 256;
                                polygon.vertex_indices = polygon.normal_indices = indices.data();
                                std::array<uint32_t, 3> unused_normal_indices{UINT32_MAX, UINT32_MAX, UINT32_MAX};
                                if (light_variant == 7 || light_variant == 8) {
                                    polygon.flags |= 512;
                                    polygon.normal_indices = unused_normal_indices.data();
                                }
                                polygon.uvs = uv.data();
                                polygon.colors = colours.data();
                                polygon.scratch = scratch.data();
                                polygon.material = &material;
                                zmod::Model model{};
                                model.vertices = positions.data();
                                model.normals = normals.data();
                                model.polygons = &polygon;
                                const auto field = [&](unsigned offset, auto value) {
                                    std::memcpy(model.header + offset, &value, sizeof(value));
                                };
                                const unsigned flags =
                                    unsigned(lit) | (fogged ? 2u : 0u) | (no_sun ? 32u : 0u);
                                field(8, flags);
                                field(0x10, 1u);
                                field(0x14, 3u);
                                field(0x18, light_variant == 8 ? 0u : 3u);
                                field(0x50, 2.f);
                                field(0x54, 10.f);
                                zcls::Node node{};
                                node.model = &model;
                                const auto initial_stamp = fresh_bake ? 0u : UINT32_MAX;
                                node.put<uint32_t>(0xc0, initial_stamp);
                                zmth::Mat34 identity{{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}};
                                zmth::matrix_stack() = {};
                                zmth::matrix_stack().slot[0] = &identity;
                                zmth::matrix_stack().identity[0] = 1;
                                zmth::view().view = identity;
                                zmth::view().camera = identity;
                                if (light_variant == 6) {
                                    zmth::view().view = {{0, 0, -1, 0, 1, 0, 1, 0, 0, 0, 0, 4}};
                                    zmth::view().camera = {{0, 0, 1, 0, 1, 0, -1, 0, 0, 4, 0, 0}};
                                }
                                zmth::projection() = {};
                                auto &projection = zmth::projection();
                                projection.near_z = 1;
                                projection.far_z = 10;
                                projection.fx_near = projection.fy_near = projection.cx =
                                    projection.cy = 16;
                                if (patterned_check) {
                                    projection.fx_near = projection.fy_near = 1000.f;
                                    projection.cx = 1720.f;
                                    projection.cy = 630.f;
                                }
                                zmod::draw_state() = {};
                                auto &state = zmod::draw_state();
                                state.static_lights = cache;
                                state.vertex_shading = vertex_normals;
                                state.clip.near_z = 1;
                                state.clip.far_z = 10;
                                state.clip.side_1c =
                                    std::bit_cast<std::uint32_t>(float(canvas_width));
                                state.clip.side_20 =
                                    std::bit_cast<std::uint32_t>(float(canvas_height));
                                zmod::draw_buffers() = {};
                                zmod::clip2d() = {};
                                for (unsigned i = 0; i < 64; ++i) {
                                    auto &work = zmod::clip2d().work[i];
                                    work.light[0] = .25f;
                                    work.light[1] = .375f + float(i) / 256;
                                    work.light[2] = .125f;
                                    work.color[0] = 19.25f + float(i);
                                    work.color[1] = 89.5f - float(i);
                                    work.color[2] = 201.75f - float(i);
                                }
                                // A prior point-lit producer can leave these slots nonzero.
                                // Fog-only drawing preserves them even when the packed TL output is
                                // identical.
                                const bool state_witness = !lit && fogged && !vertex_normals &&
                                                           !varying_colour && !fog_variant &&
                                                           !clipping;
                                zmod::clip3d_buffers() = {};
                                zmod::clip2d().shadow.count = 2;
                                zmod::clip3d_buffers().shadow_count = 3;
                                zmod::draw_hooks() = {};
                                zmod::clouds() = {};
                                zmod::clouds().on = light_variant != 0;
                                zmod::clouds().u = -.125f;
                                zmod::clouds().v = .375f;
                                zmod::lighting() = {};
                                zmod::lighting().mask_base = 1;
                                zmod::lighting().mask = &zmod::lighting().mask_base;
                                zmod::lighting().stale[0] = .125f;
                                zmod::lighting().stale[1] = .25f;
                                zmod::lighting().stale[2] = .5f;
                                zmod::lighting().rec_extra[65][1] = .375f;
                                zmod::bake_state().stale[0] = .75f;
                                zmod::bake_state().stale[1] = .875f;
                                zmod::bake_state().stale[2] = .625f;
                                zcls::Light light{};
                                light.put<std::uint32_t>(
                                    0xb0, 8 | 512 |
                                              (cache && !omission_check && constant_cache_check != 1
                                                   ? 256
                                                   : 0));
                                light.put<float>(0x98, -1);
                                light.put<float>(0x9c, .5f);
                                light.put<float>(0xa0, .2f);
                                zmod::light_list() = {};
                                zmod::light_list().any = zmod::light_list().count = 1;
                                zmod::light_list().directed = 23;
                                zmod::light_list().list[0].data = &light;
                                zmod::fog() = {};
                                auto &fog = zmod::fog();
                                fog.on = fogged;
                                fog.near_range = 1;
                                fog.near_sq = 1;
                                fog.far_range = 8;
                                fog.far_sq = 64;
                                fog.inv_range = 1.f / 7;
                                fog.alt_low = -10;
                                fog.alt_high = 5;
                                fog.inv_alt = 1.f / 15;
                                fog.color[0] = 17.f / 255.f;
                                fog.color[1] = 89.f / 255.f;
                                fog.color[2] = 203.f / 255.f;
                                if (fog_variant == 4) {
                                    fog.color[0] = .3001f;
                                    fog.color[1] = .4002f;
                                    fog.color[2] = .5003f;
                                }
                                if (fog_variant) {
                                    fog.near_range = fog_variant == 1 ? -8.f : -7.9952f;
                                    fog.near_sq = 64;
                                    fog.inv_range = 1.f / 16;
                                    fog.alt_low = 100;
                                    fog.alt_high = 200;
                                    fog.inv_alt = .01f;
                                }
                                if (fog_variant == 3) {
                                    // Real native scoped-fog byte witness for double _hypotf.
                                    fog.near_range = 1.8095649480819702f;
                                    fog.far_range =
                                        std::nextafter(std::nextafter(fog.near_range, 2.f), 2.f);
                                    fog.inv_range = 1.f / (fog.far_range - fog.near_range);
                                }
                                std::unique_ptr<zmod::ScopedRenderFog> fog_scope;
                                if (fogged && fog_variant != 5)
                                    fog_scope = std::make_unique<zmod::ScopedRenderFog>(
                                        fog_variant == 3 ? 800.f : 8.f, fog_variant == 1   ? 1e9f
                                                                        : fog_variant == 2 ? 10000.f
                                                                        : fog_variant == 3 ? 800.f
                                                                                           : 10.f);
                                const auto &active_fog = zmod::render_fog();
                                const auto edge = zmod::render_fog_edge();
                                zmod::fog_calc() = {};
                                zmod::fog_calc().camera_to_world[1][1] = 1;
                                zrndr::device_fog() = {};
                                zrndr::device_fog().mix[0] = .25f;
                                zrndr::device_fog().mix[1] = .5f;
                                zrndr::device_fog().mix[2] = .75f;
                                zrndr::device_fog().send = zvid::send_fog_color;
                                zvid::device_state() = {};
                                zvid::device_state().z_write = 1;
                                zvid::draw_state() = {};
                                zvid::draw_state().fog = fogged;
                                zfix::options().fixed = true;
                                zvid::install_model_draw_table();
                                const auto initial_work = zmod::clip2d();
                                const auto initial_scratch = scratch;
                                const auto initial_lighting = zmod::lighting();
                                const auto initial_list = zmod::light_list();
                                const auto initial_buffers = zmod::draw_buffers();
                                const auto initial_calc = zmod::fog_calc();
                                const auto initial_device_fog = zrndr::device_fog();
                                if (omission_check) {
                                    std::strcpy(entry.name, "598-omission");
                                    require(zmod::alpha_polygon_hidden(polygon),
                                            "Native omission fixture requires its named control");
                                    auto expected_work = initial_work;
                                    auto expected_buffers = initial_buffers;
                                    auto expected_calc = initial_calc;
                                    auto expected_fog = initial_device_fog;
                                    auto expected_lighting = initial_lighting;
                                    auto expected_list = initial_list;
                                    auto expected_scratch = initial_scratch;
                                    uint32_t expected_stamp{};
                                    for (unsigned route = 0; route < 2; ++route) {
                                        zvid::device_state().primitive = 5;
                                        zmod::clip2d() = initial_work;
                                        zmod::clip3d_buffers() = {};
                                        zmod::clip3d_buffers().shadow_count = 3;
                                        zmod::lighting() = initial_lighting;
                                        zmod::light_list() = initial_list;
                                        zmod::draw_buffers() = initial_buffers;
                                        zmod::fog_calc() = initial_calc;
                                        zrndr::device_fog() = initial_device_fog;
                                        scratch = initial_scratch;
                                        node.put<uint32_t>(0xc0, initial_stamp);
                                        zvid::set_render3d(route ? renderer.get() : nullptr);
                                        const auto before = renderer->geometry_statistics();
                                        if (route)
                                            renderer->begin_scene();
                                        {
                                            zvid::ProducerWorldScope world;
                                            world.begin_emission();
                                            zmod::draw_model(&node, clip_mask);
                                        }
                                        require(zvid::transparent_queue().count == 0,
                                                "Native omission emitted a hidden polygon");
                                        require(zvid::device_state().primitive == 6,
                                                "Native omission lost the final fan primitive");
                                        if (!route) {
                                            expected_work = zmod::clip2d();
                                            expected_buffers = zmod::draw_buffers();
                                            expected_calc = zmod::fog_calc();
                                            expected_fog = zrndr::device_fog();
                                            expected_lighting = zmod::lighting();
                                            expected_list = zmod::light_list();
                                            expected_scratch = scratch;
                                            expected_stamp = node.get<uint32_t>(0xc0);
                                        } else {
                                            const auto after = renderer->geometry_statistics();
                                            require(after.submitted_models ==
                                                            before.submitted_models + 1 &&
                                                        after.cpu_draw_calls ==
                                                            before.cpu_draw_calls &&
                                                        after.transparent_gpu_pieces ==
                                                            before.transparent_gpu_pieces,
                                                    "Native omission did not retain production "
                                                    "admission");
                                            for (unsigned i = 0; i < 64; ++i)
                                                require(
                                                    !std::memcmp(zmod::clip2d().work[i].light,
                                                                 expected_work.work[i].light, 24),
                                                    "Native omission changed skipped shared work");
                                            require(
                                                !std::memcmp(zmod::draw_buffers().cam,
                                                             expected_buffers.cam, 36) &&
                                                    !std::memcmp(zmod::draw_buffers().normals,
                                                                 expected_buffers.normals, 36) &&
                                                    !std::memcmp(zmod::fog_calc().factor,
                                                                 expected_calc.factor, 12) &&
                                                    !std::memcmp(zrndr::device_fog().color,
                                                                 expected_fog.color, 12) &&
                                                    !std::memcmp(zrndr::device_fog().sent,
                                                                 expected_fog.sent, 12) &&
                                                    zmod::lighting().vertex_normals ==
                                                        expected_lighting.vertex_normals &&
                                                    zmod::draw_buffers().poly_normals ==
                                                        expected_buffers.poly_normals &&
                                                    zmod::light_list().list[0].full ==
                                                        expected_list.list[0].full &&
                                                    zmod::light_list().list[0].reach ==
                                                        expected_list.list[0].reach &&
                                                    zmod::clip2d().shadow.count ==
                                                        expected_work.shadow.count &&
                                                    zmod::clip3d_buffers().shadow_count == 3 &&
                                                    scratch == expected_scratch &&
                                                    node.get<uint32_t>(0xc0) == expected_stamp &&
                                                    expected_stamp == zcls::frames().update_frame,
                                                "Native omission lost prelude/fresh bake "
                                                "continuation");
                                            renderer->end_scene();
                                        }
                                    }
                                    zvid::set_render3d(saved_renderer);
                                    std::puts(
                                        "Native alpha omission: production admission, zero pieces; "
                                        "native shared work/fog; exact constant-one cache commit "
                                        "passed");
                                    return;
                                }
                                // Null transport keeps the real native queue and draw table, with
                                // no geometry handoff or renderer adapter contributing oracle
                                // attributes.
                                zvid::set_render3d(nullptr);
                                require(zvid::transparent_queue().count == 0,
                                        "Native alpha oracle queue was not empty");
                                if (!screen_witness)
                                    zmod::draw_model(&node, clip_mask);
                                else {
                                    auto &clip = zmod::clip2d();
                                    for (unsigned i = 0; i < 3; ++i) {
                                        const unsigned file = 2 - i;
                                        clip.tl[i].sx = positions[3 * file];
                                        clip.tl[i].sy = positions[3 * file + 1];
                                        clip.tl[i].sz = positions[3 * file + 2];
                                        clip.tl[i].tu = uv[2 * file];
                                        clip.tl[i].tv = uv[2 * file + 1];
                                        std::copy_n(colours.data() + 3 * file, 3,
                                                    clip.work[i].color);
                                    }
                                    zmod::ScreenClip rect{};
                                    rect.right = float(target_width);
                                    rect.bottom = float(target_height);
                                    int count = 3;
                                    require(zmod::clip2d_textured(rect, &count),
                                            "Native 126.5 oracle clipped away");
                                    zvid::device_state().primitive = 6;
                                    const auto &table = zmod::draw_table();
                                    table.textured(table.ctx, count, &texture, 1.f, 0);
                                }
                                const float native_point_slot = zmod::clip2d().work[0].light[1];
                                const auto native_work = zmod::clip2d();
                                const auto native_lighting = zmod::lighting();
                                const auto native_list = zmod::light_list();
                                const auto native_buffers = zmod::draw_buffers();
                                const auto native_camera_clip = zmod::clip3d_buffers();
                                const auto native_calc = zmod::fog_calc();
                                const auto native_device_fog = zrndr::device_fog();
                                const auto native_bake = zmod::bake_state();
                                const auto native_point_light = zvid::point_light();
                                const auto native_scratch = scratch;
                                const auto native_stamp = node.get<uint32_t>(0xc0);
                                const auto &queue = zvid::transparent_queue();
                                require(queue.count == 1,
                                        "Native alpha oracle did not emit exactly one polygon");
                                const auto &native = queue.polys[0];
                                if (fog_variant == 1)
                                    for (int i = 0; i < native.count; ++i)
                                        require(native.verts[i].specular == 0x80000000u,
                                                "Uniform half-fog oracle did not retain native "
                                                "byte 128");
                                if (fog_variant == 3) {
                                    require(native.count == 3 &&
                                                native.verts[2].specular == 0xff000000u,
                                            "Native double-hypot witness lost visibility byte 255");
                                    volatile float xx = positions[0] * positions[0];
                                    volatile float zz = positions[2] * positions[2];
                                    volatile float sum = xx + zz;
                                    const float shortcut = std::sqrt(sum);
                                    volatile float difference = shortcut - active_fog.near_range;
                                    volatile float amount = difference * active_fog.inv_range;
                                    volatile float scaled = amount * 255.f;
                                    volatile float visibility = 255.5f - scaled;
                                    require(
                                        int(visibility) == 128,
                                        "Binary32 hypot shortcut no longer changes the fog byte");
                                    std::puts("Native hypotf byte witness: binary64 path 255; "
                                              "binary32 shortcut 128");
                                }
                                std::vector<platform::TLVertex> cpu(native.count);
                                std::memcpy(cpu.data(), native.verts, cpu.size() * sizeof(cpu[0]));
                                if (screen_witness)
                                    require(((cpu[0].diffuse >> 16) & 255) == 126,
                                            "Native 126.5 witness did not pack interpolated colour "
                                            "to 126");
                                zvid::reset_producer_transport();
                                zvid::set_render3d(renderer.get());

                                std::vector<std::uint32_t> words(abi::header_words);
                                const auto u = [&](unsigned at, std::uint32_t value) {
                                    words[at] = value;
                                };
                                const auto f = [&](unsigned at, float value) {
                                    words[at] = std::bit_cast<std::uint32_t>(value);
                                };
                                const auto append = [&](const auto &values) {
                                    const auto offset = unsigned(words.size());
                                    const auto bytes = values.size() * sizeof(values[0]);
                                    words.resize(words.size() + bytes / 4);
                                    std::memcpy(words.data() + offset, values.data(), bytes);
                                    return offset;
                                };
                                u(abi::version, 5984);
                                u(abi::stateful, 1);
                                u(abi::model_flags, flags);
                                u(abi::vertices, 3);
                                u(abi::normals, light_variant == 8 ? 0u : 3u);
                                u(abi::polygons, 1);
                                u(abi::clip_mask, screen_witness ? 15u : clip_mask);
                                u(abi::screen_input, screen_witness);
                                f(abi::near_z, 1);
                                f(abi::clip_near, 1);
                                f(abi::far_z, 10);
                                f(abi::fx, projection.fx_near);
                                f(abi::fy, projection.fy_near);
                                f(abi::cx, projection.cx);
                                f(abi::cy, projection.cy);
                                f(abi::right, float(canvas_width));
                                f(abi::bottom, float(canvas_height));
                                f(abi::backface, state.backface);
                                u(abi::vertex_shading, vertex_normals);
                                u(abi::fixed, !screen_witness);
                                u(abi::precision53, 1);
                                u(abi::identity, light_variant != 6);
                                u(abi::light_enabled, lit);
                                u(abi::cache, cache);
                                u(abi::refresh_cache, fresh_bake);
                                u(abi::no_sun, no_sun);
                                u(abi::light_flags, light.get<uint32_t>(0xb0));
                                u(abi::cloud_enabled, light_variant != 0);
                                std::memcpy(words.data() + abi::cloud_camera, zmth::view().camera.m,
                                            48);
                                f(abi::cloud_scale, zmod::clouds().scale);
                                f(abi::cloud_u, zmod::clouds().u);
                                f(abi::cloud_v, zmod::clouds().v);
                                f(abi::cloud_amplitude, zmod::clouds().amplitude);
                                f(abi::cloud_base, zmod::clouds().base);
                                f(abi::diffuse, .5f);
                                f(abi::ambient, .2f);
                                f(abi::direction + 2, -1);
                                f(abi::matrix, 1);
                                f(abi::matrix + 4, 1);
                                f(abi::matrix + 8, 1);
                                if (light_variant == 6)
                                    std::memcpy(words.data() + abi::matrix, zmth::view().view.m,
                                                48);
                                f(abi::fog_y + 1, 1);
                                u(abi::fog_enabled, fogged);
                                f(abi::fog_near, active_fog.near_range);
                                f(abi::fog_far, active_fog.far_range);
                                f(abi::fog_inv, active_fog.inv_range);
                                f(abi::fog_near_sq, active_fog.near_sq);
                                f(abi::fog_far_sq, active_fog.far_sq);
                                f(abi::fog_low, active_fog.alt_low);
                                f(abi::fog_high, active_fog.alt_high);
                                f(abi::fog_inv_alt, active_fog.inv_alt);
                                f(abi::edge_start, edge.start);
                                f(abi::edge_inv, edge.inverse_range);
                                f(abi::centre + 2, 2);
                                f(abi::radius, 10);
                                u(abi::position_offset, append(positions));
                                u(abi::normal_offset, append(normals));
                                const unsigned p = unsigned(words.size());
                                words.resize(p + abi::polygon_words);
                                u(abi::polygon_offset, p);
                                u(p + abi::flags, polygon.flags);
                                u(p + abi::indices, append(indices));
                                u(p + abi::normal_indices, append(indices));
                                u(p + abi::colours, append(colours));
                                u(p + abi::uv, append(uv));
                                u(p + abi::baked, append(initial_scratch));
                                const auto reserve = [&](unsigned at, unsigned size) {
                                    const auto offset = unsigned(words.size());
                                    words.resize(offset + size);
                                    u(at, offset);
                                };
                                reserve(abi::camera_offset, 9);
                                reserve(abi::rotated_offset, 9);
                                reserve(abi::factor_offset, 3);
                                reserve(abi::record_offset, 128 * 8);
                                std::memcpy(words.data() + words[abi::record_offset],
                                            initial_work.work, sizeof(initial_work.work));
                                reserve(p + abi::output, 128 * 8);
                                reserve(p + abi::output_indices, (abi::capacity - 2) * 3);
                                if (!scenarios) {
                                    auto aliased = words;
                                    aliased[abi::record_offset] = aliased[abi::position_offset];
                                    bool rejected = false;
                                    try {
                                        abi::validate_words(aliased);
                                    } catch (const std::invalid_argument &) {
                                        rejected = true;
                                    }
                                    require(rejected,
                                            "Native alpha accepted a writable/source alias");
                                }
                                if (!screen_witness && clipping == 1 && !lit && !fogged &&
                                    !vertex_normals && !varying_colour) {
                                    zmth::Mat34 local;
                                    zmth::push(&local);
                                    zmth::load_model_view();
                                    platform::CpuDrawDiagnostic diagnostic;
                                    bool submitted;
                                    {
                                        zvid::ProducerWorldScope world;
                                        world.begin_emission();
                                        submitted =
                                            zmod::submit_geometry(node, &diagnostic, clip_mask);
                                    }
                                    zmth::pop();
                                    require(
                                        !submitted &&
                                            diagnostic.reason ==
                                                cc::geometry::CpuReason::transparent_native_state,
                                        "Clipped retained-state variant escaped no-wait admission");
                                }
                                if (!scenarios && !review_only)
                                    check_native_alpha_parallel_batches(words);
                                if (fog_variant == 5) {
                                    require(edge.inverse_range == 0, "Unscoped fog witness unexpectedly has a scope");
                                    words[abi::native_inputs] = 1;
                                    words[abi::needs] = zmod::prepare_alpha_model(model);
                                    std::memcpy(words.data() + words[abi::camera_offset], zmod::draw_buffers().cam, 36);
                                    std::memcpy(words.data() + words[abi::rotated_offset], zmod::draw_buffers().normals, 36);
                                    std::memcpy(words.data() + words[abi::factor_offset], zmod::fog_calc().factor, 12);
                                }
                                auto compact_case = compact_native_alpha_fixture(words);
                                require(renderer->compute_native_alpha(words),
                                        "Native alpha polygon kernel unavailable");
                                require(renderer->compute_native_alpha(compact_case),
                                        "Compact raw-case serial/parallel oracle unavailable");
                                if (!scenarios) {
                                    // Changing vertex-shading or fresh-bake inputs would change
                                    // the oracle itself. Only poison indices already unread here.
                                    if (!words[abi::vertex_shading] && !words[abi::refresh_cache]) {
                                        for (auto count : {0u, words[abi::normals]}) {
                                            auto unused_normals = words;
                                            unused_normals[p + abi::flags] |= 512;
                                            unused_normals[abi::normals] = count;
                                            std::fill_n(unused_normals.data() + unused_normals[p + abi::normal_indices], 3, UINT32_MAX);
                                            require(renderer->compute_native_alpha(unused_normals) &&
                                                        unused_normals[p + abi::output_count] == words[p + abi::output_count] &&
                                                        !std::memcmp(unused_normals.data() + unused_normals[p + abi::output],
                                                                     words.data() + words[p + abi::output],
                                                                     words[p + abi::output_count] * 32),
                                                    "Unused normal indices changed native alpha admission/output");
                                        }
                                    }
                                    auto guarded = words;
                                    guarded[abi::native_inputs] = 1;
                                    guarded[p + abi::skip_native] = 1;
                                    guarded[p + abi::reserved_indices] = 6;
                                    std::fill_n(guarded.data() + guarded[p + abi::output_indices], 6, 0xdeadbeefu);
                                    std::fill_n(guarded.data() + guarded[p + abi::output], 8, 0xdeadbeefu);
                                    require(renderer->compute_native_alpha(guarded) &&
                                                std::all_of(guarded.begin() + guarded[p + abi::output_indices],
                                                            guarded.begin() + guarded[p + abi::output_indices] + 6,
                                                            [](auto index) { return index == 0; }) &&
                                                guarded[guarded[p + abi::output]] == 0 &&
                                                guarded[guarded[p + abi::output] + 3] == 0x3f800000u,
                                            "Culled alpha retained drawable words from a dirty arena");
                                    cc_mw3_re::testing::set_native_hypot_contract_for_test(*renderer, false);
                                    auto diagnostic_hypot = words;
                                    diagnostic_hypot[abi::native_inputs] = 0;
                                    diagnostic_hypot[abi::model_flags] = 2;
                                    diagnostic_hypot[abi::fog_enabled] = 1;
                                    diagnostic_hypot[abi::edge_inv] = std::bit_cast<uint32_t>(.125f);
                                    bool diagnostic_refused = false;
                                    try {
                                        (void)renderer->compute_native_alpha(diagnostic_hypot);
                                    } catch (const std::runtime_error &error) {
                                        diagnostic_refused = std::string_view(error.what()).find("qualified UCRT hypotf") != std::string_view::npos;
                                    }
                                    require(diagnostic_refused, "GPU hypot diagnostic lost its runtime qualification");
                                    cc_mw3_re::testing::set_native_hypot_contract_for_test(*renderer, std::nullopt);
                                    auto prelude = words;
                                    prelude[abi::native_inputs] = 1;
                                    for (unsigned i = 0; i < 9; ++i)
                                        prelude[prelude[abi::position_offset] + i] =
                                            std::bit_cast<uint32_t>(1e5f);
                                    require(
                                        renderer->compute_native_alpha(prelude) &&
                                            prelude[p + abi::output_count] ==
                                                words[p + abi::output_count] &&
                                            !std::memcmp(prelude.data() + prelude[p + abi::output],
                                                         words.data() + words[p + abi::output],
                                                         words[p + abi::output_count] * 32),
                                        "Native shade ignored authoritative CPU prelude inputs");
                                }
                                require(words[abi::status] == 0,
                                        "Native alpha polygon arithmetic refused a fixture");
                                if (fresh_bake)
                                    require(!std::memcmp(words.data() + words[p + abi::baked],
                                                         native_scratch.data(),
                                                         sizeof(native_scratch)),
                                            "Native alpha fresh bake differs from native cache "
                                            "payload");
                                if (state_witness) {
                                    require(
                                        native_point_slot == .375f &&
                                            words[words[abi::record_offset] + 1] ==
                                                std::bit_cast<std::uint32_t>(.375f),
                                        "Native-state continuation lost the retained point slot");
                                    std::puts(
                                        "Native-state continuation witness: fog-only native point "
                                        "slot 0.375; GPU state exchange 0.375");
                                }
                                if (fogged && !lit && !vertex_normals && !varying_colour &&
                                    clipping == 0) {
                                    auto refused = words;
                                    refused[abi::edge_inv] = 0;
                                    refused[abi::native_inputs] = 0;
                                    refused[abi::status] = 0;
                                    require(!renderer->compute_native_alpha(refused) &&
                                                refused[abi::status] == 1,
                                            "Unscoped native fog escaped the raw arithmetic domain "
                                            "refusal");
                                }
                                if (fog_variant && fog_variant < 3)
                                    require(words[p + abi::varying] == 0,
                                            "Uniform-light fixture did not take the indexed native "
                                            "clip route");
                                const auto count = words[p + abi::output_count];
                                require(count == cpu.size(),
                                        "Native alpha polygon clipping count differs");
                                std::vector<platform::TLVertex> gpu(count);
                                std::memcpy(gpu.data(), words.data() + words[p + abi::output],
                                            gpu.size() * sizeof(gpu[0]));
                                if (std::memcmp(cpu.data(), gpu.data(),
                                                cpu.size() * sizeof(cpu[0])))
                                    std::fprintf(
                                        stderr,
                                        "Native alpha raw mismatch lit=%d fog=%d normals=%d "
                                        "colour=%d clip=%u fog_variant=%u\n",
                                        lit, fogged, vertex_normals, varying_colour, clipping,
                                        fog_variant);
                                require(!std::memcmp(cpu.data(), gpu.data(),
                                                     cpu.size() * sizeof(cpu[0])),
                                        "Native raw shade/clip/pack differs from independent "
                                        "draw_model "
                                        "bytes");
                                if (!screen_witness) {
                                    for (unsigned i = 0; i < 64; ++i) {
                                        if (std::memcmp(words.data() + words[abi::record_offset] +
                                                            i * 8,
                                                        native_work.work[i].light, 24))
                                            std::fprintf(
                                                stderr,
                                                "Light state differs slot=%u lit=%d fog=%d "
                                                "normals=%d colour=%d clip=%u variant=%u\n",
                                                i, lit, fogged, vertex_normals, varying_colour,
                                                clipping, light_variant);
                                        require(
                                            !std::memcmp(words.data() + words[abi::record_offset] +
                                                             i * 8,
                                                         native_work.work[i].light, 24),
                                            "Native alpha shared light-work continuation differs");
                                    }
                                    require(words[abi::light_vertex_normals] ==
                                                    unsigned(native_lighting.vertex_normals) &&
                                                words[abi::poly_vertex_normals] ==
                                                    unsigned(native_buffers.poly_normals),
                                            "Native alpha normal-selector continuation differs");
                                }
                                auto neighbour = cpu;
                                for (auto &v : neighbour) {
                                    v.sx += patterned_check ? 80.f : 2.f;
                                    v.sz += .01f;
                                    v.rhw = v.sz;
                                }
                                std::array<std::vector<std::uint32_t>, 2> pixels;
                                for (unsigned route = 0; route < 2; ++route) {
                                    renderer->begin_scene();
                                    renderer->clear(true, 0, 0, 255);
                                    platform::DrawState draw;
                                    draw.texture = handle;
                                    draw.blend = draw.alpha_modulate = true;
                                    draw.depth_write = false;
                                    draw.fog = fogged;
                                    draw.queue = platform::DrawQueue::Transparent;
                                    zrndr::device_fog() = native_device_fog;
                                    zvid::send_fog_color();
                                    if (state_witness)
                                        renderer->set_fog_color(56, 134, 12);
                                    const auto &vertices = route ? gpu : cpu;
                                    renderer->draw(platform::Primitive::kFan, vertices.data(),
                                                   int(vertices.size()), draw);
                                    if (patterned_check)
                                        renderer->draw(platform::Primitive::kFan, neighbour.data(),
                                                       int(neighbour.size()), draw);
                                    renderer->end_scene();
                                    int width{}, height{};
                                    require(renderer->read_back(&pixels[route], &width, &height),
                                            "Native alpha fixture readback failed");
                                }
                                require(pixels[0] == pixels[1],
                                        "Native alpha raw-kernel exact pixel mismatch");
                                if (!screen_witness) {
                                    const auto production_stamp =
                                        fresh_bake ? native_stamp : initial_stamp;
                                    const auto production_scratch =
                                        fresh_bake ? native_scratch : initial_scratch;
                                    if (fresh_bake && !constant_cache_check) {
                                        // The actual native producer above supplied this cache.
                                        // Refuse a fresh nonconstant GPU-owned cache atomically;
                                        // qualify the subsequent already-current CPU cache input.
                                        scratch = initial_scratch;
                                        node.put<uint32_t>(0xc0, initial_stamp);
                                        zmth::Mat34 local;
                                        zmth::push(&local);
                                        zmth::load_model_view();
                                        platform::CpuDrawDiagnostic diagnostic;
                                        bool submitted;
                                        {
                                            zvid::ProducerWorldScope world;
                                            world.begin_emission();
                                            submitted =
                                                zmod::submit_geometry(node, &diagnostic, clip_mask);
                                        }
                                        zmth::pop();
                                        require(!submitted &&
                                                    diagnostic.reason ==
                                                        cc::geometry::CpuReason::
                                                            transparent_native_cache &&
                                                    scratch == initial_scratch &&
                                                    node.get<uint32_t>(0xc0) == initial_stamp,
                                                "Fresh nonconstant cache escaped atomic no-wait "
                                                "refusal");
                                    }
                                    const auto reset_production_state = [&] {
                                        zmod::clip2d() = initial_work;
                                        if (clipping)
                                            for (auto &work : zmod::clip2d().work)
                                                work.light[1] = 0;
                                        zmod::lighting() = initial_lighting;
                                        zmod::light_list() = initial_list;
                                        zmod::draw_buffers() = initial_buffers;
                                        zmod::fog_calc() = initial_calc;
                                        zrndr::device_fog() = initial_device_fog;
                                        scratch = constant_cache_check ? initial_scratch
                                                                       : production_scratch;
                                        node.put<uint32_t>(0xc0, constant_cache_check
                                                                     ? initial_stamp
                                                                     : production_stamp);
                                    };
                                    reset_production_state();
                                    if (clipping) {
                                        // Independent native oracle for the zero-point invariant,
                                        // including partial and failed native clip passes.
                                        zvid::set_render3d(nullptr);
                                        {
                                            zvid::ProducerWorldScope world;
                                            world.begin_emission();
                                            zmod::draw_model(&node, clip_mask);
                                        }
                                        for (const auto &work : zmod::clip2d().work)
                                            require(std::bit_cast<uint32_t>(work.light[1]) == 0,
                                                    "Native clipping changed an all-positive-zero "
                                                    "point array");
                                        require(zvid::transparent_queue().count == 1 &&
                                                    zvid::transparent_queue().polys[0].count ==
                                                        int(cpu.size()) &&
                                                    !std::memcmp(
                                                        zvid::transparent_queue().polys[0].verts,
                                                        cpu.data(), cpu.size() * sizeof(cpu[0])),
                                                "Zero-point native clip oracle changed the "
                                                "reference TL stream");
                                        zvid::reset_producer_transport();
                                        zvid::set_render3d(renderer.get());
                                        reset_production_state();
                                    }
                                    cc_mw3_re::testing::set_native_hypot_contract_for_test(*renderer, false);
                                    const auto host_checks = cc_mw3_re::testing::native_alpha_state_for_test(*renderer).hypot_contract_checks;
                                    renderer->begin_scene();
                                    renderer->clear(true, 0, 0, 255);
                                    const auto before = renderer->geometry_statistics();
                                    {
                                        zvid::ProducerWorldScope world;
                                        world.begin_emission();
                                        zmod::draw_model(&node, clip_mask);
                                        const auto submitted = renderer->geometry_statistics();
                                        if (submitted.submitted_models !=
                                            before.submitted_models + 1)
                                            std::fprintf(
                                                stderr,
                                                "Production admission failed lit=%d fog=%d "
                                                "normals=%d colour=%d variant=%u fog_variant=%u\n",
                                                lit, fogged, vertex_normals, varying_colour,
                                                light_variant, fog_variant);
                                        require(submitted.submitted_models ==
                                                        before.submitted_models + 1 &&
                                                    submitted.unsupported_models ==
                                                        before.unsupported_models,
                                                "Production raw alpha source did not migrate");
                                        require(zvid::transparent_queue().count == 1 &&
                                                    zvid::transparent_queue().polys[0].verts ==
                                                        nullptr,
                                                "Production alpha emitted a CPU TL stream");
                                        for (unsigned i = 0; i < 64; ++i)
                                            require(std::bit_cast<uint32_t>(
                                                        zmod::clip2d().work[i].light[1]) ==
                                                        (clipping
                                                             ? 0u
                                                             : std::bit_cast<uint32_t>(
                                                                   native_work.work[i].light[1])),
                                                    "Production alpha retained point continuation "
                                                    "differs");
                                        require(submitted.alpha_scenes == before.alpha_scenes,
                                                "Alpha admission split a world/HUD scene");
                                        require(submitted.alpha_fence_waits ==
                                                        before.alpha_fence_waits &&
                                                    submitted.alpha_host_readbacks ==
                                                        before.alpha_host_readbacks,
                                                "Production alpha waited or read back state");
                                        require(!std::memcmp(zmod::draw_buffers().cam,
                                                             native_buffers.cam, 36) &&
                                                    !std::memcmp(zmod::draw_buffers().normals,
                                                                 native_buffers.normals,
                                                                 vertex_normals ? 36 : 0),
                                                "Production alpha transformed-state continuation "
                                                "differs");
                                        require(zmod::lighting().vertex_normals ==
                                                        native_lighting.vertex_normals &&
                                                    zmod::draw_buffers().poly_normals ==
                                                        native_buffers.poly_normals &&
                                                    zmod::light_list().list[0].full ==
                                                        native_list.list[0].full &&
                                                    zmod::light_list().list[0].reach ==
                                                        native_list.list[0].reach,
                                                "Production alpha light-selection continuation "
                                                "differs");
                                        require(!std::memcmp(zrndr::device_fog().color,
                                                             native_device_fog.color, 12) &&
                                                    !std::memcmp(zrndr::device_fog().sent,
                                                                 native_device_fog.sent, 12) &&
                                                    !std::memcmp(zmod::fog_calc().factor,
                                                                 native_calc.factor, 12),
                                                "Production alpha fog continuation differs");
                                        require(
                                            !std::memcmp(zmod::lighting().stale,
                                                         native_lighting.stale, 12) &&
                                                !std::memcmp(zmod::lighting().rec_extra,
                                                             native_lighting.rec_extra,
                                                             sizeof(native_lighting.rec_extra)) &&
                                                !std::memcmp(zmod::bake_state().stale,
                                                             native_bake.stale, 12) &&
                                                zmod::light_list().directed ==
                                                    native_list.directed &&
                                                !std::memcmp(zrndr::device_fog().mix,
                                                             native_device_fog.mix, 12) &&
                                                !std::memcmp(&zvid::point_light(),
                                                             &native_point_light,
                                                             sizeof(native_point_light)) &&
                                                node.get<uint32_t>(0xc0) == production_stamp &&
                                                scratch == production_scratch,
                                            "Production alpha changed excluded light/cache state");
                                        require(zmod::clip2d().shadow.count ==
                                                        native_work.shadow.count &&
                                                    zmod::clip3d_buffers().shadow_count ==
                                                        native_camera_clip.shadow_count &&
                                                    zmod::lighting().rec == native_lighting.rec &&
                                                    zmod::lighting().cam == native_lighting.cam &&
                                                    zmod::lighting().normals ==
                                                        native_lighting.normals,
                                                "Production alpha shared-buffer state differs");
                                        if (state_witness) {
                                            // Intervening CPU work changes the fog read by the
                                            // native sorter.
                                            auto &sent = zrndr::device_fog().sent;
                                            sent[0] = 55.5f;
                                            sent[1] = 133.5f;
                                            sent[2] = 11.5f;
                                            zvid::send_fog_color();
                                        }
                                        if (patterned_check) {
                                            auto *queued_neighbour = zvid::queue_transparent(
                                                6, int(neighbour.size()), &texture);
                                            require(queued_neighbour != nullptr,
                                                    "CPU neighbour queue allocation failed");
                                            std::memcpy(queued_neighbour, neighbour.data(),
                                                        neighbour.size() * sizeof(neighbour[0]));
                                        }
                                        zvid::flush_transparent();
                                    }
                                    renderer->end_scene();
                                    const auto completed = renderer->geometry_statistics();
                                    require(completed.alpha_fence_waits ==
                                                    before.alpha_fence_waits &&
                                                completed.alpha_host_readbacks ==
                                                    before.alpha_host_readbacks,
                                            "Production alpha recording waited or read back state");
                                    std::vector<uint32_t> production_pixels;
                                    int width{}, height{};
                                    const bool read =
                                        renderer->read_back(&production_pixels, &width, &height);
                                    if (production_pixels != pixels[0]) {
                                        unsigned mismatches = 0;
                                        for (unsigned i = 0; i < production_pixels.size(); ++i)
                                            if (production_pixels[i] != pixels[0][i]) {
                                                if (!mismatches)
                                                    std::fprintf(stderr,
                                                                 "Production first pixel %u "
                                                                 "native=%08x gpu=%08x\n",
                                                                 i, pixels[0][i],
                                                                 production_pixels[i]);
                                                ++mismatches;
                                            }
                                        std::fprintf(stderr,
                                                     "Production pixels differ: %u lit=%d fog=%d "
                                                     "normals=%d colour=%d clip=%u\n",
                                                     mismatches, lit, fogged, vertex_normals,
                                                     varying_colour, clipping);
                                    }
                                    require(
                                        read && production_pixels == pixels[0],
                                        "Production GPU-resident alpha differs from native pixels");
                                    require(cc_mw3_re::testing::native_alpha_state_for_test(*renderer).hypot_contract_checks == host_checks,
                                            "Production alpha consulted the diagnostic UCRT contract");
                                    cc_mw3_re::testing::set_native_hypot_contract_for_test(*renderer, std::nullopt);
                                    // The next real CPU producer must initialize the omitted TL
                                    // scratch before consuming it and observe the continued state.
                                    for (auto &work : zmod::clip2d().work) {
                                        work.light[0] = work.light[2] =
                                            std::numeric_limits<float>::quiet_NaN();
                                        std::fill_n(work.color, 3,
                                                    std::numeric_limits<float>::quiet_NaN());
                                    }
                                    for (auto &normal : zmod::draw_buffers().poly_normal)
                                        std::fill_n(normal, 3,
                                                    std::numeric_limits<float>::quiet_NaN());
                                    zvid::set_render3d(nullptr);
                                    zmod::draw_model(&node, clip_mask);
                                    require(
                                        zvid::transparent_queue().count == 1 &&
                                            zvid::transparent_queue().polys[0].count ==
                                                int(cpu.size()) &&
                                            !std::memcmp(zvid::transparent_queue().polys[0].verts,
                                                         cpu.data(), cpu.size() * sizeof(cpu[0])),
                                        "CPU producer after GPU alpha observed different "
                                        "continuation");
                                    zvid::reset_producer_transport();
                                    zvid::set_render3d(renderer.get());
                                    if (!scenarios && !constant_cache_check && !patterned_check) {
                                        const auto refused = [&](auto change,
                                                                 cc::geometry::CpuReason expected,
                                                                 uint32_t refusal_mask = 0x3f) {
                                            const auto keep_state = zmod::draw_state();
                                            const auto keep_buffers = zmod::draw_buffers();
                                            const auto keep_work = zmod::clip2d();
                                            const auto keep_camera = zmod::clip3d_buffers();
                                            const auto keep_calc = zmod::fog_calc();
                                            const auto keep_lighting = zmod::lighting();
                                            const auto keep_list = zmod::light_list();
                                            const auto keep_fog = zmod::fog();
                                            const auto keep_device_fog = zrndr::device_fog();
                                            const auto keep_hooks = zmod::draw_hooks();
                                            const auto keep_flags = polygon.flags;
                                            const auto keep_light_flags = light.get<uint32_t>(0xb0);
                                            const auto keep_stamp = node.get<uint32_t>(0xc0);
                                            const int rounding = std::fegetround();
                                            change();
                                            const auto expected_state = zmod::draw_state();
                                            const auto expected_lighting = zmod::lighting();
                                            const auto expected_list = zmod::light_list();
                                            const auto expected_buffers = zmod::draw_buffers();
                                            const auto expected_work = zmod::clip2d();
                                            const auto expected_camera = zmod::clip3d_buffers();
                                            const auto expected_calc = zmod::fog_calc();
                                            const auto expected_device = zrndr::device_fog();
                                            const auto expected_scratch = scratch;
                                            const auto expected_stamp = node.get<uint32_t>(0xc0);
                                            const auto expected_queue_count = zvid::transparent_queue().count;
                                            const auto expected_queue_vertices = zvid::transparent_queue().vertex_count;
                                            zmth::Mat34 local;
                                            zmth::push(&local);
                                            zmth::load_model_view();
                                            platform::CpuDrawDiagnostic diagnostic;
                                            bool submitted;
                                            {
                                                zvid::ProducerWorldScope world;
                                                world.begin_emission();
                                                submitted =
                                                    zmod::submit_geometry(node, &diagnostic, refusal_mask);
                                            }
                                            zmth::pop();
                                            // This assertion deliberately precedes every restore.
                                            require(!submitted && diagnostic.reason == expected &&
                                                !std::memcmp(&zmod::draw_state(), &expected_state, sizeof(expected_state)) &&
                                                !std::memcmp(&zmod::lighting(), &expected_lighting, sizeof(expected_lighting)) &&
                                                !std::memcmp(&zmod::light_list(), &expected_list, sizeof(expected_list)) &&
                                                !std::memcmp(&zmod::draw_buffers(), &expected_buffers, sizeof(expected_buffers)) &&
                                                !std::memcmp(&zmod::clip2d(), &expected_work, sizeof(expected_work)) &&
                                                !std::memcmp(&zmod::clip3d_buffers(), &expected_camera, sizeof(expected_camera)) &&
                                                !std::memcmp(&zmod::fog_calc(), &expected_calc, sizeof(expected_calc)) &&
                                                !std::memcmp(&zrndr::device_fog(), &expected_device, sizeof(expected_device)) &&
                                                scratch == expected_scratch && node.get<uint32_t>(0xc0) == expected_stamp &&
                                                zvid::transparent_queue().count == expected_queue_count &&
                                                zvid::transparent_queue().vertex_count == expected_queue_vertices,
                                                "Native alpha refusal mutated state before restoration");
                                            zmod::draw_state() = keep_state;
                                            zmod::draw_buffers() = keep_buffers;
                                            zmod::clip2d() = keep_work;
                                            zmod::clip3d_buffers() = keep_camera;
                                            zmod::fog_calc() = keep_calc;
                                            zmod::lighting() = keep_lighting;
                                            zmod::light_list() = keep_list;
                                            zmod::fog() = keep_fog;
                                            zrndr::device_fog() = keep_device_fog;
                                            zmod::draw_hooks() = keep_hooks;
                                            polygon.flags = keep_flags;
                                            light.put<uint32_t>(0xb0, keep_light_flags);
                                            node.put<uint32_t>(0xc0, keep_stamp);
                                            field(8, flags);
                                            std::fesetround(rounding);
                                            require(!submitted && diagnostic.reason == expected &&
                                                        zvid::transparent_queue().count == expected_queue_count,
                                                    "Native alpha unsupported variant escaped "
                                                    "atomic admission");
                                        };
                                        using Reason = cc::geometry::CpuReason;
                                        {
                                            const auto keep_positions = positions;
                                            const auto keep_projection = projection;
                                            const auto keep_work = zmod::clip2d();
                                            const auto keep_camera = zmod::clip3d_buffers();
                                            const auto keep_buffers = zmod::draw_buffers();
                                            const auto keep_calc = zmod::fog_calc();
                                            refused(
                                                [&] {
                                                    field(8, 1u);
                                                    polygon.flags = 3 | 256;
                                                    positions = {1e5f, 1e5f,   1e5f,  0,    2e5f,
                                                                 1e5f, -1e-6f, 1e-6f, 1e-6f};
                                                    projection.near_z = state.clip.near_z = 1e-6f;
                                                    projection.far_z = state.clip.far_z = 1e6f;
                                                    projection.fx_near = projection.fy_near = 1e6f;
                                                    projection.cx = projection.cy = 0;
                                                    state.static_lights = 0;
                                                    for (auto &work : zmod::clip2d().work)
                                                        work.light[1] = 0;
                                                    model.invalidate_render_geometry();
                                                },
                                                Reason::transparent_native_arithmetic);
                                            positions = keep_positions;
                                            projection = keep_projection;
                                            zmod::clip2d() = keep_work;
                                            zmod::clip3d_buffers() = keep_camera;
                                            zmod::draw_buffers() = keep_buffers;
                                            zmod::fog_calc() = keep_calc;
                                            model.invalidate_render_geometry();
                                            std::puts(
                                                "Native alpha finite perspective refusal passed");
                                        }
                                        refused([&] { zmod::lighting().tint_on = 1; },
                                                Reason::transparent_native_lighting);
                                        refused(
                                            [&] {
                                                field(8, 1u);
                                                light.put<uint32_t>(0xb0, 512);
                                            },
                                            Reason::transparent_native_lighting);
                                        refused(
                                            [&] {
                                                field(8, 1u);
                                                zmod::light_list().count = 2;
                                            },
                                            Reason::transparent_native_lighting);
                                        refused([&] { polygon.flags |= 1024; },
                                                Reason::transparent_native_state);
                                        {
                                            const auto keep_positions = positions;
                                            for (uint32_t partial_mask : {1u, 2u, 4u, 8u}) {
                                                // Every partial mask must still reject clipping at
                                                // an edge absent from that mask with retained point.
                                                positions = partial_mask == 1 ? std::array<float, 9>{-1, -1, 2, 1, -1, 2, 0, 5, 2}
                                                                              : std::array<float, 9>{-5, -1, 2, 1, -1, 2, 0, 1, 2};
                                                model.invalidate_render_geometry();
                                                refused([] {}, Reason::transparent_native_state, partial_mask);
                                                const auto mask_state = zmod::draw_state();
                                                const auto mask_work = zmod::clip2d();
                                                const auto mask_buffers = zmod::draw_buffers();
                                                const auto mask_calc = zmod::fog_calc();
                                                const auto mask_device = zrndr::device_fog();
                                                const auto mask_fog = zmod::fog();
                                                std::array<float, 64> native_points{};
                                                std::vector<platform::TLVertex> following;
                                                for (unsigned route = 0; route < 2; ++route) {
                                                    zmod::draw_state() = mask_state;
                                                    zmod::clip2d() = mask_work;
                                                    zmod::draw_buffers() = mask_buffers;
                                                    zmod::fog_calc() = mask_calc;
                                                    zrndr::device_fog() = mask_device;
                                                    zmod::fog() = mask_fog;
                                                    zmod::fog().on = 1;
                                                    field(8, 2u);
                                                    zvid::set_render3d(route ? renderer.get() : nullptr);
                                                    model.invalidate_render_geometry();
                                                    zmod::draw_model(&node, partial_mask);
                                                    require(zvid::transparent_queue().count == 1 &&
                                                                zvid::transparent_queue().polys[0].verts,
                                                            "Partial-mask retained-point oracle did not take the native clipper");
                                                    zvid::reset_producer_transport();
                                                    positions = keep_positions;
                                                    zvid::set_render3d(nullptr);
                                                    zmod::draw_model(&node, 0);
                                                    const auto &next = zvid::transparent_queue().polys[0];
                                                    require(zvid::transparent_queue().count == 1 && next.verts,
                                                            "Following-model state oracle did not emit native vertices");
                                                    if (!route) {
                                                        following.assign(next.verts, next.verts + next.count);
                                                        for (unsigned i = 0; i < 64; ++i)
                                                            native_points[i] = zmod::clip2d().work[i].light[1];
                                                    } else {
                                                        require(next.count == int(following.size()) &&
                                                                    !std::memcmp(next.verts, following.data(), following.size() * sizeof(following[0])),
                                                                "Partial-mask alpha changed the following model's native output");
                                                        for (unsigned i = 0; i < 64; ++i)
                                                            require(std::bit_cast<uint32_t>(native_points[i]) ==
                                                                        std::bit_cast<uint32_t>(zmod::clip2d().work[i].light[1]),
                                                                    "Partial-mask alpha changed following-model point state");
                                                    }
                                                    zvid::reset_producer_transport();
                                                    positions = partial_mask == 1 ? std::array<float, 9>{-1, -1, 2, 1, -1, 2, 0, 5, 2}
                                                                                  : std::array<float, 9>{-5, -1, 2, 1, -1, 2, 0, 1, 2};
                                                }
                                                zmod::draw_state() = mask_state;
                                                zmod::clip2d() = mask_work;
                                                zmod::draw_buffers() = mask_buffers;
                                                zmod::fog_calc() = mask_calc;
                                                zrndr::device_fog() = mask_device;
                                                zmod::fog() = mask_fog;
                                                field(8, flags);
                                                zvid::set_render3d(renderer.get());
                                            }
                                            positions = keep_positions;
                                            model.invalidate_render_geometry();
                                        }
                                        zvid::transparent_queue().count = zvid::TransparentQueue::kMaxPolys;
                                        refused([] { std::fill_n(&zmod::draw_buffers().cam[0][0], 9, -12345.f); },
                                                Reason::transparent_queue_capacity);
                                        zvid::transparent_queue().count = 0;
                                        cc_mw3_re::testing::set_native_alpha_storage_limit_for_test(*renderer, 1);
                                        refused([] { std::fill_n(&zmod::draw_buffers().cam[0][0], 9, -12345.f); },
                                                Reason::transparent_clip_capacity);
                                        cc_mw3_re::testing::set_native_alpha_storage_limit_for_test(*renderer, 0);
                                        refused([&] { std::fesetround(FE_UPWARD); },
                                                Reason::transparent_native_state);
                                        refused([&] { zrndr::device_fog().send = [] {}; },
                                                Reason::transparent_native_state);
                                        refused([&] { zmod::draw_state().clip.far_z = 1e9f; },
                                                Reason::transparent_native_arithmetic);
                                        refused(
                                            [&] {
                                                field(8, 1u);
                                                node.put<uint32_t>(0xc0, 0);
                                                zmod::draw_state().static_lights = 1;
                                                zmod::draw_hooks().refresh_static =
                                                    [](void *, zmod::Model *, zcls::Node *) {};
                                            },
                                            Reason::transparent_native_cache);
                                        {
                                            const std::size_t packet_limit = 4 *
                                                (abi::header_words + 64 + 7 * 3 + 6 * 3 + abi::polygon_words + 8 * 3 +
                                                 2 * abi::capacity * 8 + (abi::capacity - 2) * 3);
                                            cc_mw3_re::testing::set_native_alpha_storage_limit_for_test(*renderer, packet_limit);
                                            const auto before_batch = renderer->geometry_statistics();
                                            renderer->begin_scene();
                                            renderer->clear(true, 0, 0, 255);
                                            {
                                                zvid::ProducerWorldScope world;
                                                world.begin_emission();
                                                zmod::draw_model(&node, 0);
                                                zmod::draw_model(&node, 0);
                                                require(zvid::transparent_queue().count == 2,
                                                        "Aggregate alpha limit refused a model that fits alone");
                                                zvid::flush_transparent();
                                            }
                                            renderer->end_scene();
                                            renderer->drain();
                                            const auto after_batch = renderer->geometry_statistics();
                                            require(after_batch.alpha_batches == before_batch.alpha_batches + 2 &&
                                                        after_batch.alpha_fence_waits == before_batch.alpha_fence_waits &&
                                                        after_batch.alpha_host_readbacks == before_batch.alpha_host_readbacks,
                                                    "Aggregate alpha capacity did not split ordered scenes without alpha waits/readbacks");
                                            cc_mw3_re::testing::set_native_alpha_storage_limit_for_test(*renderer, 0);
                                        }
                                        {
                                            auto *keep_indices = polygon.normal_indices;
                                            refused([&] {
                                                field(8, 1u);
                                                polygon.flags = 3 | 512;
                                                polygon.normal_indices = unused_normal_indices.data();
                                                state.vertex_shading = 0;
                                                state.static_lights = 1;
                                                node.put<uint32_t>(0xc0, 0);
                                                light.put<uint32_t>(0xb0, 8 | 256 | 512);
                                            }, Reason::transparent_native_cache);
                                            polygon.normal_indices = keep_indices;
                                        }
                                        enum class AlphaFailure { compute_pipeline, scene_pipeline, queue };
                                        for (const auto failure : {AlphaFailure::compute_pipeline, AlphaFailure::scene_pipeline, AlphaFailure::queue})
                                        for (const auto mode : {"partial", "gpu"}) {
                                            sdlfe::CoreCriticalAssets failed_options;
                                            failed_options.geometry = mode;
                                            struct PipelineFailureReset {
                                                ~PipelineFailureReset() {
                                                    mw34::vkscene::native_alpha_pipeline_failure_for_test.store(VK_SUCCESS);
                                                    mw34::vkscene::native_alpha_scene_pipeline_failure_for_test.store(VK_SUCCESS);
                                                    mw34::vkscene::graphics_queue_without_compute_for_test.store(false);
                                                }
                                            } reset_failure;
                                            if (failure == AlphaFailure::compute_pipeline)
                                                mw34::vkscene::native_alpha_pipeline_failure_for_test.store(VK_ERROR_INITIALIZATION_FAILED);
                                            else if (failure == AlphaFailure::scene_pipeline)
                                                mw34::vkscene::native_alpha_scene_pipeline_failure_for_test.store(VK_ERROR_INITIALIZATION_FAILED);
                                            else
                                                mw34::vkscene::graphics_queue_without_compute_for_test.store(true);
                                            auto failed = make_check_renderer(window, backend, {}, failed_options);
                                            require(failed->supports_native_alpha() == (failure == AlphaFailure::scene_pipeline),
                                                    "Native alpha support did not follow the startup failure");
                                            cc_mw3_re::testing::warm_scene_pipelines_for_test(*failed);
                                            require(!failed->supports_native_alpha() && !failed->supports_sorted_model_geometry(),
                                                    "A missing queue or pipeline advertised native alpha support");
                                            zvid::set_render3d(failed.get());
                                            const auto before_state = zmod::draw_state();
                                            const auto before_buffers = zmod::draw_buffers();
                                            platform::CpuDrawDiagnostic diagnostic;
                                            bool threw = false, submitted = false;
                                            zmth::Mat34 local;
                                            zmth::push(&local);
                                            zmth::load_model_view();
                                            try {
                                                zvid::ProducerWorldScope world;
                                                world.begin_emission();
                                                submitted = zmod::submit_geometry(node, &diagnostic, 0x3f);
                                            } catch (const std::runtime_error &error) {
                                                threw = std::string_view(error.what()).starts_with("Strict GPU geometry:");
                                            }
                                            zmth::pop();
                                            require(!submitted && threw == (std::string_view(mode) == "gpu") &&
                                                        diagnostic.reason == Reason::texture_alpha_type &&
                                                        failed->geometry_statistics().unsupported_models == 1 &&
                                                        !std::memcmp(&zmod::draw_state(), &before_state, sizeof(before_state)) &&
                                                        !std::memcmp(&zmod::draw_buffers(), &before_buffers, sizeof(before_buffers)),
                                                    "Pipeline build failure lost counted CPU/strict admission or changed native state");
                                        }
                                        zvid::set_render3d(renderer.get());
                                        sdlfe::CoreCriticalAssets strict_options;
                                        strict_options.geometry = "gpu";
                                        auto strict = make_check_renderer(window, backend, {},
                                                                          strict_options);
                                        strict->set_viewport(0, 0, 32, 32);
                                        const auto old_handle = texture.handle;
                                        texture.handle =
                                            strict->create_texture(1, 1, texel.data(), 0);
                                        zvid::set_render3d(strict.get());
                                        for (bool full_queue : {false, true}) {
                                            const auto keep = zmod::draw_buffers();
                                            std::fill_n(&zmod::draw_buffers().cam[0][0], 9, -12345.f);
                                            const auto before_buffers = zmod::draw_buffers();
                                            const auto before_state = zmod::draw_state();
                                            const auto before_light = zmod::lighting();
                                            const auto before_list = zmod::light_list();
                                            const auto before_calc = zmod::fog_calc();
                                            const auto before_device = zrndr::device_fog();
                                            zvid::transparent_queue().count = full_queue ? zvid::TransparentQueue::kMaxPolys : 0;
                                            cc_mw3_re::testing::set_native_alpha_storage_limit_for_test(*strict, full_queue ? 0 : 1);
                                            bool threw = false;
                                            zmth::Mat34 local;
                                            zmth::push(&local);
                                            zmth::load_model_view();
                                            try {
                                                zvid::ProducerWorldScope world;
                                                world.begin_emission();
                                                (void)zmod::submit_geometry(node, nullptr, 0x3f);
                                            } catch (const std::runtime_error &error) {
                                                threw = std::string_view(error.what()).starts_with("Strict GPU geometry:");
                                            }
                                            zmth::pop();
                                            require(threw &&
                                                        !std::memcmp(&zmod::draw_buffers(), &before_buffers, sizeof(before_buffers)) &&
                                                        !std::memcmp(&zmod::draw_state(), &before_state, sizeof(before_state)) &&
                                                        !std::memcmp(&zmod::lighting(), &before_light, sizeof(before_light)) &&
                                                        !std::memcmp(&zmod::light_list(), &before_list, sizeof(before_list)) &&
                                                        !std::memcmp(&zmod::fog_calc(), &before_calc, sizeof(before_calc)) &&
                                                        !std::memcmp(&zrndr::device_fog(), &before_device, sizeof(before_device)),
                                                    "Strict backend capacity refusal changed native state before restoration");
                                            zmod::draw_buffers() = keep;
                                            zvid::transparent_queue().count = 0;
                                            cc_mw3_re::testing::set_native_alpha_storage_limit_for_test(*strict, 0);
                                        }
                                        strict->begin_scene();
                                        strict->clear(true, 0, 0, 255);
                                        {
                                            zvid::ProducerWorldScope world;
                                            world.begin_emission();
                                            zmod::draw_model(&node, 0x3f);
                                            zvid::flush_transparent();
                                        }
                                        strict->end_scene();
                                        const auto strict_stats = strict->geometry_statistics();
                                        require(
                                            strict_stats.submitted_models == 1 &&
                                                strict_stats.transparent_gpu_pieces == 1 &&
                                                strict_stats.cpu_draw_calls == 0,
                                            "Strict GPU raw alpha did not use the production path");
                                        std::vector<uint32_t> strict_pixels;
                                        require(
                                            strict->read_back(&strict_pixels, &width, &height) &&
                                                strict_pixels == pixels[0],
                                            "Strict GPU raw alpha pixel mismatch");
                                        zvid::set_render3d(renderer.get());
                                        texture.handle = old_handle;
                                        std::puts("Native alpha: partial/strict source admission; "
                                                  "pre-restore state, capacity and pipeline failure witnesses passed");
                                        const auto keep_positions = positions;
                                        const auto keep_polygon_flags = polygon.flags;
                                        const auto keep_light_flags = light.get<uint32_t>(0xb0);
                                        positions = {-1, 0, 2, 0, 0, 2, 1, 0, 2};
                                        polygon.flags = 3;
                                        light.put<uint32_t>(0xb0, 8 | 256 | 512);
                                        field(8, 1u);
                                        model.invalidate_render_geometry();
                                        std::array<uint32_t, 3> culled_cache{};
                                        std::array<float, 3> culled_work{};
                                        uint32_t culled_stamp{};
                                        for (unsigned route = 0; route < 2; ++route) {
                                            zvid::device_state().primitive = 5;
                                            zmod::draw_state().static_lights = 1;
                                            zmod::clip2d() = initial_work;
                                            zmod::lighting() = initial_lighting;
                                            zmod::light_list() = initial_list;
                                            zmod::draw_buffers() = initial_buffers;
                                            zmod::fog_calc() = initial_calc;
                                            zrndr::device_fog() = initial_device_fog;
                                            scratch.fill(0xdeadbeefu);
                                            node.put<uint32_t>(0xc0, 0);
                                            zvid::set_render3d(route ? renderer.get() : nullptr);
                                            if (route)
                                                renderer->begin_scene();
                                            {
                                                zvid::ProducerWorldScope world;
                                                world.begin_emission();
                                                zmod::draw_model(&node, 0x3f);
                                            }
                                            require(zvid::transparent_queue().count == 0,
                                                    "Culled native alpha fixture emitted vertices");
                                            require(
                                                zvid::device_state().primitive == 6,
                                                "Culled native alpha lost the final fan primitive");
                                            if (!route) {
                                                culled_cache = scratch;
                                                std::copy_n(zmod::clip2d().work[0].light, 3,
                                                            culled_work.begin());
                                                culled_stamp = node.get<uint32_t>(0xc0);
                                            } else {
                                                require(
                                                    node.get<uint32_t>(0xc0) == culled_stamp &&
                                                        scratch == culled_cache &&
                                                        !std::memcmp(zmod::clip2d().work[0].light,
                                                                     culled_work.data(), 12),
                                                    "Culled native alpha lost bake/reach/work "
                                                    "state");
                                                renderer->end_scene();
                                            }
                                        }
                                        positions = keep_positions;
                                        polygon.flags = keep_polygon_flags;
                                        light.put<uint32_t>(0xb0, keep_light_flags);
                                        field(8, flags);
                                        model.invalidate_render_geometry();
                                        std::puts("Native alpha culled-model witness: fresh "
                                                  "counted native fresh-cache fallback preserves "
                                                  "cache/stamp and pre-cull work");
                                    }
                                }
                                if (!scenarios && !constant_cache_check && !patterned_check && !review_only) {
                                    check_native_alpha_atmosphere(words);
                                    check_native_alpha_temporal(words);
                                    check_native_alpha_temporal(words, true);
                                    check_native_alpha_batch(words);
                                    check_native_alpha_arena_reuse(words);
                                    check_native_alpha_lifetime(words);
                                    auto omitted = words;
                                    omitted[p + abi::skip_native] = 1;
                                    omitted[abi::last_polygon] = 17;
                                    std::memcpy(omitted.data() + omitted[abi::record_offset],
                                                initial_work.work, sizeof(initial_work.work));
                                    require(renderer->compute_native_alpha(omitted) &&
                                                omitted[p + abi::output_count] == 0 &&
                                                omitted[p + abi::visible] == 0 &&
                                                omitted[abi::last_polygon] == 0 &&
                                                !std::memcmp(
                                                    omitted.data() + omitted[abi::record_offset],
                                                    initial_work.work, sizeof(initial_work.work)),
                                            "Native alpha omission retained polygon state/output "
                                            "metadata");
                                    auto reused = words;
                                    for (unsigned i = 0; i < 3; ++i)
                                        reused[reused[abi::position_offset] + 3 * i + 2] =
                                            std::bit_cast<std::uint32_t>(20.f);
                                    require(
                                        renderer->compute_native_alpha(reused) &&
                                            reused[p + abi::output_count] == 0 &&
                                            reused[p + abi::visible] == 1,
                                        "Native alpha retained an old output range after far cull");
                                }
                                ++scenarios;
                            }
    require(cc_mw3_re::testing::native_alpha_state_for_test(*renderer).scene_pipelines ==
                warmed.scene_pipelines,
            "A blended model built a scene pipeline after mission loading");
    zvid::set_render3d(saved_renderer);
    if (constant_cache_check)
        std::printf(
            "Native alpha constant-cache kind %u: %u exact input/payload/stamp/TL/pixel cases\n",
            constant_cache_check, scenarios);
    else
        std::printf(
            "Native raw alpha compute: %u lit/fog/normal/colour/near/screen cases; exact TL "
            "bytes and pixels\n",
            scenarios);
}
