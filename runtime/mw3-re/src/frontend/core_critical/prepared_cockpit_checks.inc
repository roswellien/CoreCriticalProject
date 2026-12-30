// #971: a pack's HD cockpit through the real cockpit walk. An asset-free mech
// root -> torso -> cockpit tree is walked with zcls::render_node, so the hook
// in render_object3d, the live-state reader and the renderer's cockpit path
// all run as in the game. Every fixture file is written here, in a temporary
// folder, and removed afterwards.

namespace cockpit_checks {

using prepared_fixture::CockpitQuad;

// Camera space is x right, y down, z forward; the fixture's projection maps
// x/z * 20 + 32 to a pixel, so z = 3 spans x -4.8..4.8 across 64 pixels.
const CockpitQuad kFrame{"frame", {-4, -1, 3}, {2, 0, 0}, {0, 2, 0}};
const CockpitQuad kScreen0{"screen0", {-1, -4, 3}, {2, 0, 0}, {0, 2, 0}};
const CockpitQuad kScreen1{"screen1", {-4, -4, 3}, {2, 0, 0}, {0, 2, 0}};
const CockpitQuad kScreen5{"screen5", {2, -4, 3}, {2, 0, 0}, {0, 2, 0}};
const CockpitQuad kGlass{"glass", {-1, -1, 3}, {5, 0, 0}, {0, 5, 0}};

// Pixel centre of a point at depth 3.
std::size_t pixel_at(float x, float y) {
    const int column = int(x / 3 * 20 + 32), row = int(y / 3 * 20 + 32);
    return std::size_t(row) * 64 + std::size_t(column);
}
std::uint32_t rgb(std::uint32_t pixel) { return pixel & 0xffffffU; }

struct PackFiles {
    std::filesystem::path folder;
    std::vector<std::filesystem::path> written;
    ~PackFiles() {
        std::error_code error;
        for (const auto &file : written)
            std::filesystem::remove(file, error);
        std::filesystem::remove(folder, error);
    }
    std::string write(const std::string &name, const std::string &bytes) {
        const auto path = folder / name;
        std::ofstream(path, std::ios::binary) << bytes;
        written.push_back(path);
        return path.u8string();
    }
};

// One native node with a single quad (two triangles) drawn with `material`.
struct NativeQuad {
    std::array<float, 12> positions{};
    std::array<float, 8> uvs{0, 0, 1, 0, 1, 1, 0, 1};
    std::array<std::uint32_t, 6> indices{0, 1, 2, 0, 2, 3};
    zmod::Material material{};
    std::array<zmod::Polygon, 2> polygons{};
    zmod::Model model{};
    explicit NativeQuad(const CockpitQuad &quad) {
        for (unsigned corner = 0; corner < 4; ++corner) {
            const float along_right = corner == 1 || corner == 2 ? 1.f : 0.f;
            const float along_up = corner >= 2 ? 1.f : 0.f;
            for (unsigned axis = 0; axis < 3; ++axis)
                positions[corner * 3 + axis] = quad.origin[axis] +
                                               along_right * quad.right[axis] +
                                               along_up * quad.up[axis];
        }
        material.alpha = 255;
        for (unsigned index = 0; index < 2; ++index) {
            auto &polygon = polygons[index];
            polygon.flags = 3 | 0x100; // Three corners, two-sided.
            polygon.vertex_indices = &indices[index * 3];
            polygon.uvs = uvs.data();
            polygon.material = &material;
        }
        model.vertices = positions.data();
        model.polygons = polygons.data();
        const std::uint32_t vertex_count = 4, polygon_count = 2;
        std::memcpy(model.header + 0x14, &vertex_count, sizeof vertex_count);
        std::memcpy(model.header + 0x10, &polygon_count, sizeof polygon_count);
    }
};

// The native state a walk touches, restored on exit.
struct NativeState {
    std::unique_ptr<zcls::SceneWalk> scene = std::make_unique<zcls::SceneWalk>(zcls::scene_walk());
    zmod::WalkState walk = zmod::walk_state();
    zmod::DrawState draw = zmod::draw_state();
    zmod::Lighting lighting = zmod::lighting();
    zmod::Fog fog = zmod::fog();
    zmod::Zones zones = zmod::zones();
    zmth::MatrixStack stack = zmth::matrix_stack();
    zmth::View view = zmth::view();
    zmth::Projection projection = zmth::projection();
    platform::Render3D *renderer = zvid::render3d();
    std::uint32_t frame = zcls::frames().frame;
    float dt = ztimer::state().dt;
    ~NativeState() {
        zvid::set_render3d(renderer);
        zcls::scene_walk() = *scene;
        zmod::walk_state() = walk;
        zmod::draw_state() = draw;
        zmod::lighting() = lighting;
        zmod::fog() = fog;
        zmod::zones() = zones;
        zmth::matrix_stack() = stack;
        zmth::view() = view;
        zmth::projection() = projection;
        zcls::frames().frame = frame;
        ztimer::state().dt = dt;
    }
};

// Native draws the walk reached: the name of each node handed to the model
// draw callback, which submits it through the owned geometry handoff.
std::vector<std::string> g_native_draws;
// A node the callback still records but does not submit (case 11: its
// texture is released, so drawing it natively would throw as well).
std::string g_native_draw_not_submitted;

struct Tree {
    std::unique_ptr<zcls::Node, int (*)(zcls::Node *)> mech{zcls::object3d_create(),
                                                            zcls::tree_destroy};
    zcls::Node *torso{}, *root{}, *glass{}, *screen{}, *grill{}, *crack{}, *pane{};
    std::shared_ptr<zcls::SourceAsset> mech_asset = std::make_shared<zcls::SourceAsset>();
    std::shared_ptr<zcls::SourceAsset> hud_asset = std::make_shared<zcls::SourceAsset>();
    NativeQuad glass_quad{kGlass}, screen_quad{kScreen0},
        crack_quad{{"crack", {2, 2, 3}, {1, 0, 0}, {0, 1, 0}}};
    zvid::D3DTexture screen_frames[2]{}, crack_picture{};
    zimg::TextureEntry screen_entries[2]{}, crack_entry{};
    zimg::TextureEntry *cycle_textures[2]{&screen_entries[0], &screen_entries[1]};
    zmod::Cycle cycle{};

    zcls::Node *add(const char *name, zcls::Node *parent,
                    const std::shared_ptr<zcls::SourceAsset> &asset) {
        auto *node = zcls::object3d_create();
        require(node && zcls::object3d_add_child(parent, node) == 0,
                "Cockpit fixture hierarchy failed");
        zcls::node_set_name(node, name);
        node->source_asset = asset;
        return node;
    }
    // Native textures are made by this renderer: screen frames red then
    // green, and an ARGB1555 crack picture whose second texel is transparent.
    Tree(cc_mw3_re::VulkanFrameRenderer &renderer, bool opaque_crack = false) {
        require(bool(mech), "Cockpit fixture allocation failed");
        mech_asset->name = "mech_fixture.flt";
        hud_asset->name = "mech_fixture_hud.flt";
        zcls::node_set_name(mech.get(), "fixture");
        mech->source_asset = mech_asset;
        mech->source_asset_root = true;
        torso = add("torso", mech.get(), mech_asset);
        root = add("cockpit", torso, hud_asset);
        root->source_asset_root = true;
        root->loaded_as_cockpit = true; // As mech3::hud_model marks it.
        glass = add("window", root, hud_asset);
        screen = add("cpit_ania", root, hud_asset);
        grill = add("grill", root, hud_asset);
        crack = add("crack01", grill, hud_asset);
        // The pane piece crack01 replaces: shown at rest, no native model.
        pane = add("hcrack01", grill, hud_asset);
        glass->model = &glass_quad.model;
        screen->model = &screen_quad.model;
        crack->model = &crack_quad.model;
        glass_quad.material.g = 255; // The native glass is pure green.
        const std::array<std::uint8_t, 4> red{255, 0, 0, 255}, green{0, 255, 0, 255};
        screen_frames[0].handle = renderer.create_texture(1, 1, red.data(), 1);
        screen_frames[1].handle = renderer.create_texture(1, 1, green.data(), 1);
        const std::array<std::uint8_t, 8> crack_texels{
            255, 255, 255, 255, 255, 255, 255, std::uint8_t(opaque_crack ? 255 : 0)};
        crack_picture.handle = renderer.create_texture(2, 1, crack_texels.data(), 5);
        crack_picture.type = 5;
        crack_picture.address_u = crack_picture.address_v = 3;
        for (int index = 0; index < 2; ++index)
            screen_entries[index].surface = &screen_frames[index];
        crack_entry.surface = &crack_picture;
        crack_quad.material.flags = 1;
        crack_quad.material.texture = &crack_entry;
        // CycleTextureSetOn's shape (runtime/mw3-re/docs/cockpit-damage.md).
        cycle.looping = 1;
        cycle.frame = 0xffffffffU;
        cycle.speed = 1.f;
        cycle.texture_count = 2;
        cycle.added = 2;
        cycle.textures = cycle_textures;
        screen_quad.material.flags = 1 | 4;
        screen_quad.material.cycle = &cycle;
        screen_quad.material.texture = &screen_entries[0];
        for (auto *node : {mech.get(), torso, root, glass, screen, grill, crack, pane}) {
            node->set_flags(node->flags() | 0x80004U);
            node->put<std::uint32_t>(0x2c, node->get<std::uint32_t>(0x2c) & ~1U);
        }
    }
    ~Tree() {
        for (auto *node : {glass, screen, crack})
            if (node)
                node->model = nullptr;
        for (auto *quad : {&glass_quad, &screen_quad, &crack_quad})
            quad->model.invalidate_render_geometry();
    }
};

struct Pack {
    std::string mesh, textures, marks, normals;
};

// A cockpit pack's files for `quads`, one HD texture colour per quad.
Pack write_pack(PackFiles &files, const std::string &prefix, const std::vector<CockpitQuad> &quads,
                const std::vector<std::uint16_t> &colors, const std::string &marks,
                bool normals = false) {
    std::vector<std::string> names;
    for (const auto &quad : quads)
        names.push_back(quad.owner);
    Pack pack;
    pack.mesh = files.write(prefix + ".mesh", prepared_fixture::cockpit_mesh(2, quads));
    pack.textures = files.write(prefix + ".tex", prepared_fixture::cockpit_textures(names, colors));
    pack.marks = files.write(prefix + ".marks", marks);
    if (normals) {
        // A tilted normal for every batch, one image per batch named after its
        // albedo (read_normals pairs them by name): a visible change against
        // the vertex normals.
        prepared_fixture::Bytes out;
        out.value.assign("BWNRM2\0\0", 8);
        out.u32(std::uint32_t(quads.size()));
        out.u32(std::uint32_t(quads.size()));
        for (std::uint32_t index = 0; index < quads.size(); ++index)
            out.u32(index);
        const std::uint32_t pixel = 0xffd980d9;
        std::uint64_t hash = 0xcbf29ce484222325ULL;
        for (unsigned shift = 0; shift < 32; shift += 8) {
            hash ^= std::uint8_t(pixel >> shift);
            hash *= 0x100000001b3ULL;
        }
        for (const auto &name : names) {
            out.name(name.c_str());
            out.u32(1);
            out.u32(1);
            out.u64(hash);
            out.u32(pixel);
        }
        pack.normals = files.write(prefix + ".nrm", out.value);
    }
    return pack;
}

sdlfe::PreparedCockpitBinding binding_for(const Pack &pack, const std::string &model = "fixture") {
    auto source = std::make_shared<platform::prepared::PackModelSource>();
    source->pack = "cockpit-fixture";
    auto files = std::make_shared<platform::prepared::PackFileSet>();
    for (const auto *path : {&pack.mesh, &pack.textures, &pack.marks, &pack.normals})
        if (!path->empty())
            files->files.emplace(*path, std::filesystem::file_size(std::filesystem::u8path(*path)));
    source->files = files;
    sdlfe::PreparedCockpitBinding binding{model, pack.mesh, pack.textures, pack.marks, {}, {},
                                          nullptr};
    if (!pack.normals.empty()) {
        binding.normals = pack.normals;
        source->normals = pack.normals;
    }
    binding.pack_source = std::move(source);
    return binding;
}

// One walk of the tree from the mech root at an identity pose and view.
struct Walk {
    NativeState saved;
    zmth::Mat34 identity{{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0}};
    Walk() {
        auto &walk = zcls::scene_walk();
        walk.camera = nullptr;
        walk.hidden_surface = walk.ring = walk.recompute = walk.overlay = walk.morph = 0;
        walk.opacity_top = walk.color_top = -1;
        zmod::walk_state() = {};
        zmod::walk_state().draw = [](zcls::Node *node, std::uint32_t) -> int32_t {
            g_native_draws.emplace_back(node->name());
            if (g_native_draw_not_submitted != node->name())
                zmod::submit_geometry(*node);
            return 0;
        };
        zmod::draw_state() = {};
        zmod::draw_state().clip.near_z = 1;
        zmod::draw_state().clip.far_z = 10;
        zmod::draw_state().opacity = 1;
        zmod::fog().on = 0;
        zmod::zones().mode = 0;
        zmod::set_tint(nullptr, 0.f);
        zmth::view().view = identity;
        auto &projection = zmth::projection();
        projection = {};
        projection.near_z = 1;
        projection.far_z = 10;
        projection.fx_near = projection.fy_near = 20;
        projection.cx = projection.cy = 32;
        ztimer::state().dt = 1.f;
    }
    std::vector<std::uint32_t> render(cc_mw3_re::VulkanFrameRenderer &renderer, Tree &tree,
                                      std::uint8_t red = 255, std::uint8_t blue = 0) {
        zvid::set_render3d(&renderer);
        g_native_draws.clear();
        zmth::matrix_stack() = {};
        zmth::matrix_stack().slot[0] = zmth::matrix_stack().slot[1] = &identity;
        zmth::matrix_stack().top = 1;
        renderer.clear(true, red, 0, blue);
        zcls::render_node(tree.mech.get(), 1);
        std::vector<std::uint32_t> pixels;
        int width{}, height{};
        require(renderer.read_back(&pixels, &width, &height) && width == 64 && height == 64,
                "Cockpit fixture readback lost its extent");
        return pixels;
    }
};

const std::string kMarks =
    R"({"version":1,"glass":["glass"],"screens":[{"slot":0,"material":"screen0"},)"
    R"({"slot":1,"material":"screen1"},{"slot":5,"material":"screen5"}]})";
// RGB565: frame red, screens blue / magenta / cyan, glass white.
const std::vector<std::uint16_t> kColors{0xf800, 0x001f, 0xf81f, 0x07ff, 0xffff};

} // namespace cockpit_checks

void check_gpu_prepared_cockpit(SDL_Window *window, sdlfe::RendererBackend backend) {
    using namespace cockpit_checks;
    {
        // 12. The decal picture: an opaque 2 x 1 stock picture is enlarged to
        //     the minimum size with smooth alpha, opaque in the middle, and
        //     transparent along every edge and in every corner.
        const std::vector<std::uint32_t> opaque_white(2, 0xffffffffU);
        const auto image = cc_mw3_re::make_decal_image(opaque_white, 2, 1);
        require(image.width == cc_mw3_re::kDecalImageMinSize &&
                    image.height == cc_mw3_re::kDecalImageMinSize &&
                    image.pixels.size() == std::size_t(image.width) * image.height,
                "A small decal picture was not enlarged to the minimum size");
        const auto alpha = [&](unsigned x, unsigned y) {
            return image.pixels[std::size_t(y) * image.width + x] >> 24;
        };
        const unsigned last = image.width - 1, middle = image.width / 2;
        require(alpha(middle, middle) == 255 && (image.pixels[0] & 0xffffffU) == 0xffffffU,
                "The decal picture lost its opaque middle or its colour");
        for (unsigned along = 0; along <= last; ++along)
            require(alpha(along, 0) == 0 && alpha(along, last) == 0 && alpha(0, along) == 0 &&
                        alpha(last, along) == 0,
                    "A decal picture edge is not transparent");
        // One-bit alpha comes out with soft steps: a hard 2-texel edge gets
        // in-between alpha values across it.
        const std::vector<std::uint32_t> half{0xffffffffU, 0x00ffffffU};
        const auto soft = cc_mw3_re::make_decal_image(half, 2, 1);
        std::set<std::uint32_t> middle_row;
        for (unsigned x = 0; x < soft.width; ++x)
            middle_row.insert(soft.pixels[std::size_t(soft.height / 2) * soft.width + x] >> 24);
        require(middle_row.size() > 32, "A one-bit decal edge was not smoothed");
        // A quarter crack (its impact the one opaque texel, in either corner)
        // stays a quarter: opaque at its impact corner, faded out at the far
        // corner and along the far edges.
        for (const unsigned impact : {15U, 0U}) {
            std::vector<std::uint32_t> quarter(16, 0x00ffffffU);
            quarter[impact] = 0xffffffffU;
            const auto image =
                cc_mw3_re::make_decal_image(quarter, 4, 4, cc_mw3_re::DecalLayout::quarter);
            const auto image_alpha = [&](unsigned x, unsigned y) {
                return image.pixels[std::size_t(y) * image.width + x] >> 24;
            };
            const unsigned last = image.width - 1, near_impact = impact == 0 ? 4 : last - 4,
                           far = impact == 0 ? last : 0;
            require(image.width == cc_mw3_re::kDecalImageMinSize &&
                        image_alpha(near_impact, near_impact) > 128 &&
                        image_alpha(far, far) == 0 && image_alpha(far, last / 2) == 0 &&
                        image_alpha(last / 2, far) == 0,
                    "A quarter crack did not keep its impact corner or fade from it");
        }
        require(cc_mw3_re::decal_corner_fade(.9f, .9f, 1.f, 1.f) == 1.f &&
                    cc_mw3_re::decal_corner_fade(0.f, 1.f, 1.f, 1.f) == 0.f &&
                    cc_mw3_re::decal_corner_fade(0.f, 0.f, 1.f, 1.f) == 0.f,
                "The quarter crack fade is wrong");
        // A large picture is shrunk to the maximum size by averaging.
        const std::vector<std::uint32_t> big(2048 * 2048, 0xff808080U);
        const auto shrunk = cc_mw3_re::make_decal_image(big, 2048, 2048);
        require(shrunk.width == cc_mw3_re::kDecalImageMaxSize &&
                    shrunk.height == cc_mw3_re::kDecalImageMaxSize &&
                    (shrunk.pixels[std::size_t(512) * 1024 + 512] & 0xffffffU) == 0x808080U &&
                    shrunk.pixels[std::size_t(512) * 1024 + 512] >> 24 == 255,
                "A large decal picture was not shrunk to the maximum size");
        require(cc_mw3_re::decal_edge_fade(.5f, .5f) == 1.f &&
                    cc_mw3_re::decal_edge_fade(1.f, .5f) == 0.f &&
                    cc_mw3_re::decal_edge_fade(0.f, 0.f) == 0.f,
                "The decal edge fade is wrong");
    }
    require(SDL_SetWindowSize(window, 64, 64) && SDL_SyncWindow(window), SDL_GetError());
    PackFiles files;
    files.folder = std::filesystem::temp_directory_path() /
                   ("cc-gpu-cockpit-" + std::to_string(SDL_GetPerformanceCounter()));
    require(std::filesystem::create_directory(files.folder),
            "Cockpit fixture directory already exists");
    const std::vector<CockpitQuad> quads{kFrame, kScreen0, kScreen1, kScreen5, kGlass};
    const auto pack = write_pack(files, "cockpit", quads, kColors, kMarks);
    const auto make = [&](const char *mode, std::vector<sdlfe::PreparedCockpitBinding> cockpits,
                          const char *lighting = "off", const char *azimuth = "45",
                          bool debug_normals = false) {
        sdlfe::CoreCriticalAssets options;
        options.geometry = mode;
        options.cockpits = std::move(cockpits);
        options.lighting = lighting;
        options.geometry_debug_normals = debug_normals;
        if (std::string_view(lighting) != "off") {
            options.sun_explicit = true;
            options.sun_azimuth = azimuth;
            options.sun_elevation = "35";
        }
        auto renderer = make_check_renderer(window, backend, {}, options);
        renderer->set_viewport(0, 0, 64, 64);
        return renderer;
    };
    const auto rows_for = [](producer_view_checks::Observer &observer) {
        std::vector<producer_view_checks::Observation> cockpit_rows;
        for (const auto &row : observer.rows(producer_view_checks::Stage::append))
            if (row.producer == 1)
                cockpit_rows.push_back(row);
        return cockpit_rows;
    };
    const std::size_t glass_pixel = pixel_at(0.5f, 0.f);
    const std::size_t screen0_pixel = pixel_at(0.f, -3.f);
    const std::size_t screen1_pixel = pixel_at(-3.f, -3.f);
    const std::size_t screen5_pixel = pixel_at(3.f, -3.f);
    std::map<std::string, std::vector<std::uint32_t>> baselines;

    for (const char *mode : {"partial", "gpu", "cpu-reference"}) {
        // 1. HD drawn, native not drawn; in gpu the native cycled screen
        //    would throw without the binding.
        auto renderer = make(mode, {binding_for(pack)});
        Walk walk;
        Tree tree(*renderer);
        zcls::node_set_active(tree.crack, 0);
        producer_view_checks::Observer observer;
        require(cc_mw3_re::testing::observe_producer_views(*renderer, &observer),
                "Cockpit observer unsupported");
        zcls::frames().frame = 1000;
        const auto red_background = walk.render(*renderer, tree);
        require(cc_mw3_re::testing::observe_producer_views(*renderer, nullptr),
                "Cockpit observer removal failed");
        const auto statistics = renderer->geometry_statistics();
        require(statistics.cockpit_batches == quads.size() && g_native_draws.empty(),
                "The HD cockpit did not replace the native cockpit subtree");
        for (const auto pixel : red_background)
            require(rgb(pixel) != 0x00ff00U, "A native cockpit polygon was drawn under the HD one");
        // 2. Glass: see-through with the tint, blended, tagged cockpit.
        const auto blue_background = walk.render(*renderer, tree, 0, 255);
        require(rgb(red_background[glass_pixel]) != rgb(blue_background[glass_pixel]),
                "The HD cockpit glass was not see-through");
        const auto rows = rows_for(observer);
        require(rows.size() == quads.size(), "Cockpit draws were not tagged cockpit");
        std::set<std::uint32_t> batches;
        unsigned blended_rows = 0;
        for (const auto &row : rows) {
            require(row.key_valid &&
                        row.key_instance == reinterpret_cast<std::uintptr_t>(tree.mech.get()) &&
                        row.key_generation == tree.mech->fixture_life,
                    "A cockpit draw lost its stable key");
            batches.insert(row.key_batch);
            if (row.blended) {
                ++blended_rows;
                require(!row.depth_write && row.mode[1] == (4U | (2U << 8) | (3U << 16)),
                        "The cockpit glass lost its blend or tint");
            }
        }
        require(blended_rows == 1 && batches == std::set<std::uint32_t>{0, 1, 2, 3, 4},
                "Cockpit batch keys or blend rows are wrong");
        // 4. Screens: slot 0 follows the native cycle, slot 5 keeps its own
        //    texture; a photo draw keeps the frozen frame.
        require(rgb(red_background[screen0_pixel]) == 0xff0000U,
                "Screen slot 0 does not show the native animation's frame");
        require(rgb(red_background[screen5_pixel]) == 0x00ffffU,
                "Screen slot 5 does not show its own HD texture");
        require(rgb(red_background[screen1_pixel]) == 0xff00ffU,
                "Screen slot 1 with no native animation lost its HD texture");
        zcls::frames().frame = 1001;
        require(rgb(walk.render(*renderer, tree)[screen0_pixel]) == 0x00ff00U,
                "Screen slot 0 did not follow the stepped native cycle");
        zcls::frames().frame = 1002;
        {
            zcls::interp::PhotoDrawScope photo(0.f);
            require(rgb(walk.render(*renderer, tree)[screen0_pixel]) == 0x00ff00U,
                    "A photo draw stepped the cockpit screen");
        }
        //    Only cpit_anib: slot 1 animates and slot 0 keeps its own texture.
        zcls::node_set_name(tree.screen, "cpit_anib");
        tree.screen_quad.material.texture = &tree.screen_entries[0];
        tree.cycle.index = 0;
        zcls::frames().frame = 1003;
        const auto anib = walk.render(*renderer, tree);
        require(rgb(anib[screen1_pixel]) == 0xff0000U && rgb(anib[screen0_pixel]) == 0x0000ffU,
                "The fixed screen slots did not follow cpit_anib");
        zcls::node_set_name(tree.screen, "cpit_ania");
        //    An asymmetric native frame (top half red, bottom half green, top row
        //    first as native textures are uploaded) keeps its top at the HD
        //    screen's v = 1 end, where a BWTEX1 picture has its top: the frame is
        //    the right way up, not mirrored top to bottom. kScreen0's v runs from
        //    y = -4 (v = 0) to y = -2 (v = 1).
        {
            const std::array<std::uint8_t, 16> top_red{255, 0,   0, 255, 255, 0,   0, 255,
                                                       0,   255, 0, 255, 0,   255, 0, 255};
            zvid::D3DTexture frame{};
            frame.handle = renderer->create_texture(1, 4, top_red.data(), 1);
            zimg::TextureEntry entry{};
            entry.surface = &frame;
            zimg::TextureEntry *frames[2]{&entry, &entry};
            tree.cycle.textures = frames;
            tree.screen_quad.material.texture = &entry;
            zcls::frames().frame = 1010;
            const auto upright = walk.render(*renderer, tree);
            require(rgb(upright[pixel_at(0.f, -2.3f)]) == 0xff0000U &&
                        rgb(upright[pixel_at(0.f, -3.7f)]) == 0x00ff00U,
                    "A native screen frame is drawn upside down on the HD screen");
            tree.cycle.textures = tree.cycle_textures;
            tree.screen_quad.material.texture = &tree.screen_entries[0];
            tree.cycle.index = 0;
        }
        // 3. Decal: an active crack shows its picture with its transparency
        //    on the glass, and clears on reset.
        zcls::node_set_active(tree.crack, 0);
        zcls::frames().frame = 1004;
        const auto no_crack = walk.render(*renderer, tree);
        zcls::node_set_active(tree.crack, 1);
        const auto cracked = walk.render(*renderer, tree);
        Tree opaque_tree(*renderer, true);
        const auto opaque_crack = walk.render(*renderer, opaque_tree);
        // Only the glass area: the second tree's screen cycle runs on its own.
        std::size_t footprint = 0, shown = 0, see_through = 0;
        for (std::size_t pixel = 0; pixel < no_crack.size(); ++pixel) {
            const std::size_t column = pixel % 64, row = pixel / 64;
            const bool on_glass = column > pixel_at(-1.f, 0.f) % 64 &&
                                  column < pixel_at(4.f, 0.f) % 64 &&
                                  row > pixel_at(0.f, -1.f) / 64 && row < pixel_at(0.f, 4.f) / 64;
            if (!on_glass || rgb(opaque_crack[pixel]) == rgb(no_crack[pixel]))
                continue;
            ++footprint;
            // The decal picture is smoothed and filtered, so its transparent
            // half shows as pixels much closer to the bare glass than the
            // opaque picture's, not as exactly equal ones.
            int opaque_change = 0, crack_change = 0;
            for (unsigned shift : {0U, 8U, 16U}) {
                opaque_change += std::abs(int((opaque_crack[pixel] >> shift) & 255) -
                                          int((no_crack[pixel] >> shift) & 255));
                crack_change += std::abs(int((cracked[pixel] >> shift) & 255) -
                                         int((no_crack[pixel] >> shift) & 255));
            }
            if (2 * crack_change < opaque_change)
                ++see_through;
            else
                ++shown;
        }
        if (!(footprint > 6 && shown > 2 && see_through > 2)) {
            char message[200];
            std::snprintf(message, sizeof message,
                          "An active crack did not show its picture with its transparency (%s): "
                          "%zu footprint, %zu shown, %zu see-through",
                          mode, footprint, shown, see_through);
            throw std::runtime_error(message);
        }
        //    Its size follows 0.4 x the glass's smaller extent across the eye
        //    for a crack: the 5-unit glass at depth 3 gives a 2-unit decal,
        //    13 pixels a side (up to 17 counted: filtering softens its rim).
        //    The crack is a quarter faded with the distance from its impact
        //    corner, so the far corner of that square stays clear.
        {
            int left = 64, right = -1, top = 64, bottom = -1;
            std::size_t visible = 0;
            for (std::size_t pixel = 0; pixel < no_crack.size(); ++pixel) {
                // The glass area only, as above.
                const std::size_t glass_column = pixel % 64, glass_row = pixel / 64;
                if (!(glass_column > pixel_at(-1.f, 0.f) % 64 &&
                      glass_column < pixel_at(4.f, 0.f) % 64 &&
                      glass_row > pixel_at(0.f, -1.f) / 64 && glass_row < pixel_at(0.f, 4.f) / 64))
                    continue;
                bool differs = false;
                for (unsigned shift : {0U, 8U, 16U})
                    differs = differs || std::abs(int((opaque_crack[pixel] >> shift) & 255) -
                                                  int((no_crack[pixel] >> shift) & 255)) > 8;
                if (!differs)
                    continue;
                ++visible;
                const int column = int(pixel % 64), row = int(pixel / 64);
                left = std::min(left, column);
                right = std::max(right, column);
                top = std::min(top, row);
                bottom = std::max(bottom, row);
            }
            const int width = right - left + 1, height = bottom - top + 1;
            if (!(visible > 4 && width >= 8 && width <= 17 && height >= 8 && height <= 17 &&
                  double(visible) < 0.95 * width * height)) {
                char message[200];
                std::snprintf(message, sizeof message,
                              "A crack decal's size or edge fade is wrong (%s): %d x %d pixels, "
                              "%zu shown",
                              mode, width, height, visible);
                throw std::runtime_error(message);
            }
        }
        zcls::node_set_active(tree.crack, 0);
        require(walk.render(*renderer, tree) == no_crack, "A reset crack left its decal");
        // 10. Identity: the decal is keyed after the mesh batches, and a new
        //     life for the mech root gives a new generation.
        zcls::node_set_active(tree.crack, 1);
        producer_view_checks::Observer decal_observer;
        require(cc_mw3_re::testing::observe_producer_views(*renderer, &decal_observer),
                "Cockpit decal observer unsupported");
        walk.render(*renderer, tree);
        const auto old_life = tree.mech->fixture_life;
        zcls::fixture_source_begin(tree.mech.get());
        walk.render(*renderer, tree);
        require(cc_mw3_re::testing::observe_producer_views(*renderer, nullptr),
                "Cockpit decal observer removal failed");
        bool decal_keyed = false, new_generation = false;
        for (const auto &row : rows_for(decal_observer)) {
            decal_keyed = decal_keyed || (row.key_batch == quads.size() + 0 && row.blended);
            new_generation = new_generation || (row.key_generation == tree.mech->fixture_life &&
                                                row.key_generation != old_life);
        }
        require(decal_keyed && new_generation, "Cockpit decal key or generation is wrong");
        // 5. An inactive root draws nothing, HD or native.
        const auto before_inactive = renderer->geometry_statistics().cockpit_batches;
        zcls::node_set_active(tree.root, 0);
        walk.render(*renderer, tree);
        require(renderer->geometry_statistics().cockpit_batches == before_inactive &&
                    g_native_draws.empty(),
                "An inactive cockpit root still drew");
        zcls::node_set_active(tree.root, 1);
        baselines[mode] = no_crack;
    }
    // The cpu-reference oracle agrees with the GPU paths.
    for (const char *mode : {"partial", "gpu"}) {
        const auto &gpu = baselines.at(mode), &reference = baselines.at("cpu-reference");
        for (std::size_t pixel = 0; pixel < gpu.size(); ++pixel)
            for (unsigned shift : {0U, 8U, 16U})
                require(std::abs(int((gpu[pixel] >> shift) & 255) -
                                 int((reference[pixel] >> shift) & 255)) <= 2,
                        "GPU and cpu-reference HD cockpits differ");
    }

    {
        // 1 (strict): without a binding, gpu mode throws on the native cycled
        // screen, which the HD cockpit kept out of the walk above.
        auto renderer = make("gpu", {});
        Walk walk;
        Tree tree(*renderer);
        bool threw = false;
        try {
            walk.render(*renderer, tree);
        } catch (const std::runtime_error &error) {
            threw = std::string_view(error.what()).find("Strict GPU geometry") == 0;
        }
        require(threw, "The fixture's native cockpit no longer exercises strict gpu");
    }
    {
        // 6. No binding: the native cockpit is drawn exactly as before the
        //    hook (a root hud_model did not load never reaches it).
        auto renderer = make("partial", {});
        Walk walk;
        Tree tree(*renderer);
        const auto hooked = walk.render(*renderer, tree);
        const auto drawn = g_native_draws;
        tree.root->loaded_as_cockpit = false;
        const auto pre_hook = walk.render(*renderer, tree);
        require(hooked == pre_hook && drawn == g_native_draws && drawn.size() == 3 &&
                    renderer->geometry_statistics().cockpit_batches == 0,
                "With no binding the native cockpit changed");
        require(rgb(hooked[glass_pixel]) == 0x00ff00U, "The native glass was not drawn");
    }
    {
        // 7. Legacy geometry with a binding: the renderer declines and the
        //    walk hands every native piece to the model draw callback.
        auto renderer = make("legacy", {binding_for(pack)});
        Walk walk;
        Tree tree(*renderer);
        require(!renderer->wants_prepared_cockpit(tree.root),
                "Legacy geometry accepted an HD cockpit");
        walk.render(*renderer, tree);
        require(g_native_draws.size() == 3 &&
                    renderer->geometry_statistics().cockpit_batches == 0,
                "Legacy geometry did not draw the native cockpit");
    }
    {
        // 8. A cockpit-only pack is lit: the sun and its normal map reach it.
        const auto lit_pack = write_pack(files, "lit", quads, kColors, kMarks, true);
        const auto opaque_pixel = pixel_at(-3.f, 0.f);
        const auto sample = [&](const char *azimuth, bool normals, bool debug) {
            auto renderer = make("partial", {binding_for(normals ? lit_pack : pack)}, "normal",
                                 azimuth, debug);
            Walk walk;
            Tree tree(*renderer);
            zcls::node_set_active(tree.crack, 0);
            const auto pixels = walk.render(*renderer, tree);
            if (renderer->geometry_statistics().cockpit_batches != quads.size()) {
                char message[160];
                std::snprintf(message, sizeof message,
                              "A lit cockpit-only pack did not draw: %llu batches, %zu native",
                              (unsigned long long)renderer->geometry_statistics().cockpit_batches,
                              g_native_draws.size());
                throw std::runtime_error(message);
            }
            return rgb(pixels[opaque_pixel]);
        };
        require(sample("45", false, false) != sample("225", false, false),
                "The sun direction did not reach the HD cockpit");
        require(sample("45", true, true) != sample("45", false, true),
                "The cockpit normal map did not reach the HD cockpit");
    }
    {
        // 9. Glass with no extent across the eye's view (collapsed to a point;
        //    a line seen from the side still has extent both ways): an active
        //    crack draws no decal, everything else still draws, and the
        //    binding stays enabled.
        auto flat_glass = kGlass;
        flat_glass.right = flat_glass.up = {0, 0, 0};
        const auto flat_pack = write_pack(files, "flat", {kFrame, kScreen0, kScreen1, kScreen5,
                                                          flat_glass},
                                          kColors, kMarks);
        auto renderer = make("partial", {binding_for(flat_pack)});
        Walk walk;
        Tree tree(*renderer);
        walk.render(*renderer, tree);
        walk.render(*renderer, tree);
        if (renderer->geometry_statistics().cockpit_batches != 2 * quads.size() ||
            !g_native_draws.empty()) {
            char message[160];
            std::snprintf(message, sizeof message,
                          "Degenerate glass disabled the HD cockpit or drew a decal: %llu "
                          "batches, %zu native",
                          (unsigned long long)renderer->geometry_statistics().cockpit_batches,
                          g_native_draws.size());
            throw std::runtime_error(message);
        }
    }
    for (const char *mode : {"partial", "cpu-reference"}) {
        // 11. A fault while emitting: the crack picture is released, as #496
        //     frees textures under video-memory pressure, so bind_texture
        //     refuses the decal after the opaque, screen and glass batches
        //     were already emitted. The cockpit is disabled for the session,
        //     none of its batches stay in the frame, and the native subtree
        //     draws that same frame. The frame number stays put so the screen
        //     cycle shows the same picture in both renders compared.
        auto renderer = make(mode, {binding_for(pack)});
        Walk walk;
        Tree tree(*renderer);
        // One good frame first uploads the HD textures, so the released slot
        // is not handed straight back to one of them.
        zcls::node_set_active(tree.crack, 0);
        zcls::frames().frame = 1999;
        walk.render(*renderer, tree);
        const auto good_batches = renderer->geometry_statistics().cockpit_batches;
        renderer->release_texture(tree.crack_picture.handle);
        zcls::node_set_active(tree.crack, 1);
        g_native_draw_not_submitted = "crack01";
        zcls::frames().frame = 2000;
        std::vector<std::uint32_t> faulted, native_after;
        bool escaped = false;
        // The rows of batches taken back must never reach an observer.
        producer_view_checks::Observer fault_observer;
        require(cc_mw3_re::testing::observe_producer_views(*renderer, &fault_observer),
                "Cockpit fault observer unsupported");
        try {
            faulted = walk.render(*renderer, tree);
        } catch (const std::exception &) {
            escaped = true;
        }
        require(cc_mw3_re::testing::observe_producer_views(*renderer, nullptr),
                "Cockpit fault observer removal failed");
        require(rows_for(fault_observer).empty(),
                "A cockpit emission fault left producer rows for its taken-back batches");
        const auto faulted_native = g_native_draws;
        if (!escaped)
            native_after = walk.render(*renderer, tree);
        g_native_draw_not_submitted.clear();
        require(!escaped, "A cockpit emission fault escaped the scene walk");
        if (renderer->wants_prepared_cockpit(tree.root)) {
            char message[200];
            std::snprintf(message, sizeof message,
                          "A cockpit emission fault did not disable the HD cockpit (%s): %llu "
                          "batches, %zu native",
                          mode,
                          (unsigned long long)renderer->geometry_statistics().cockpit_batches,
                          faulted_native.size());
            throw std::runtime_error(message);
        }
        require(good_batches == quads.size() && faulted_native.size() == 3 &&
                    g_native_draws == faulted_native &&
                    renderer->geometry_statistics().cockpit_batches == good_batches,
                "A cockpit emission fault did not draw the native subtree that frame");
        require(faulted == native_after,
                "A cockpit emission fault left HD cockpit batches in the frame");
        require(rgb(faulted[glass_pixel]) == 0x00ff00U,
                "The native glass was not drawn after a cockpit emission fault");
    }
    {
        // 13. The decal picture comes from the texture library by name at full
        //     precision (an HD bank's picture) when the library has it, and
        //     from the uploaded pixels only when it has not. Here the stock
        //     upload is white and the "library" picture red.
        const auto decal_colour = [&](bool library_has_it) {
            auto renderer = make("partial", {binding_for(pack)});
            Walk walk;
            Tree tree(*renderer, true);
            const std::array<std::uint8_t, 8> white{255, 255, 255, 255, 255, 255, 255, 255};
            tree.crack_picture.handle =
                renderer->create_named_texture("cpit_crack01", 2, 1, white.data(), 5);
            std::vector<std::string> asked;
            cc_mw3_re::testing::set_decal_picture_reader(
                *renderer, [&](const char *name, std::int32_t *width, std::int32_t *height,
                               std::vector<std::uint32_t> *rgba) {
                    asked.emplace_back(name);
                    if (!library_has_it)
                        return false;
                    *width = *height = 8;
                    rgba->assign(64, 0xff0000ffU); // opaque red
                    return true;
                });
            zcls::node_set_active(tree.crack, 0);
            const auto bare = walk.render(*renderer, tree);
            zcls::node_set_active(tree.crack, 1);
            const auto cracked = walk.render(*renderer, tree);
            require(asked == std::vector<std::string>{"cpit_crack01"},
                    "The decal picture was not read by its name once");
            // The decal pixel that changed most from the bare glass.
            std::uint32_t strongest = 0;
            int strongest_change = -1;
            for (std::size_t pixel = 0; pixel < bare.size(); ++pixel) {
                int change = 0;
                for (unsigned shift : {0U, 8U, 16U})
                    change += std::abs(int((cracked[pixel] >> shift) & 255) -
                                       int((bare[pixel] >> shift) & 255));
                if (rgb(cracked[pixel]) != rgb(bare[pixel]) && change > strongest_change) {
                    strongest_change = change;
                    strongest = cracked[pixel];
                }
            }
            require(strongest_change > 0, "The test crack decal did not draw");
            return strongest;
        };
        const auto library = decal_colour(true), uploaded = decal_colour(false);
        const auto channel = [](std::uint32_t pixel, unsigned shift) {
            return int((pixel >> shift) & 255);
        };
        // Read-back pixels are 0xAARRGGBB as rgb() compares them elsewhere.
        require(channel(library, 16) > channel(library, 8) + 60 &&
                    channel(library, 16) > channel(library, 0) + 60,
                "The full-precision library picture was not preferred for the decal");
        require(std::abs(channel(uploaded, 16) - channel(uploaded, 8)) < 30,
                "Without a library picture the decal did not use the uploaded pixels");
    }
    for (const char *mode : {"partial", "cpu-reference"}) {
        // 14. Damage batches placed by the pack. "cpit_crack01@crack01"
        //     follows crack01 and takes the library's picture "cpit_crack01"
        //     (left half opaque red, right half clear); "pane" follows hcrack01 and has
        //     no library picture, so it draws its own HD texture, opaque.
        //     Hidden or shown exactly as the native piece, gone again on reset,
        //     and no fallback decal is drawn.
        const CockpitQuad crack_piece{"cpit_crack01@crack01", {-4.5f, 2.f, 3}, {2, 0, 0},
                                      {0, 1.5f, 0}};
        const CockpitQuad pane_piece{"pane", {-4.5f, 3.6f, 3}, {2, 0, 0}, {0, 1, 0}};
        const std::string damage_marks =
            R"({"version":1,"glass":["glass"],"screens":[{"slot":0,"material":"screen0"}],)"
            R"("damage":[{"material":"cpit_crack01@crack01","piece":"crack01"},)"
            R"({"material":"pane","piece":"hcrack01"}]})";
        std::vector<std::uint16_t> colors = kColors;
        colors.push_back(0x07e0); // the crack piece's own texture: green, never shown
        colors.push_back(0xffe0); // the pane: yellow
        const auto damage_pack =
            write_pack(files, "damage", {kFrame, kScreen0, kScreen1, kScreen5, kGlass, crack_piece,
                                         pane_piece},
                       colors, damage_marks);
        auto renderer = make(mode, {binding_for(damage_pack)});
        cc_mw3_re::testing::set_decal_picture_reader(
            *renderer, [](const char *name, std::int32_t *width, std::int32_t *height,
                          std::vector<std::uint32_t> *rgba) {
                if (std::string_view(name) != "cpit_crack01")
                    return false;
                *width = *height = 8;
                rgba->assign(64, 0x000000ffU); // red, alpha 0
                for (unsigned y = 0; y < 8; ++y)
                    for (unsigned x = 0; x < 4; ++x)
                        (*rgba)[y * 8 + x] = 0xff0000ffU; // left half opaque
                return true;
            });
        Walk walk;
        Tree tree(*renderer);
        const auto crack_left = pixel_at(-4.f, 2.75f), crack_right = pixel_at(-2.9f, 2.75f);
        const auto pane_pixel = pixel_at(-3.5f, 4.1f);
        const auto blue = [&]() { return walk.render(*renderer, tree, 0, 255); };
        const auto batches = [&]() { return renderer->geometry_statistics().cockpit_batches; };
        zcls::node_set_active(tree.crack, 0);
        const auto before_rest = batches();
        const auto rest = blue();
        const auto rest_batches = batches() - before_rest;
        zcls::node_set_active(tree.crack, 1);
        zcls::node_set_active(tree.pane, 0); // cpit_effects_explosion hides the pane
        const auto before_hit = batches();
        const auto hit = blue();
        const auto hit_batches = batches() - before_hit;
        zcls::node_set_active(tree.crack, 0);
        zcls::node_set_active(tree.pane, 1);
        const auto reset = blue();
        char message[240];
        std::snprintf(message, sizeof message,
                      "Cockpit damage batches are wrong (%s): rest %06x/%06x/%06x %llu batches, "
                      "hit %06x/%06x/%06x %llu batches",
                      mode, unsigned(rgb(rest[crack_left])), unsigned(rgb(rest[crack_right])),
                      unsigned(rgb(rest[pane_pixel])), (unsigned long long)rest_batches,
                      unsigned(rgb(hit[crack_left])), unsigned(rgb(hit[crack_right])),
                      unsigned(rgb(hit[pane_pixel])), (unsigned long long)hit_batches);
        // At rest: no crack (the clear colour shows), the pane drawn yellow.
        require(rgb(rest[crack_left]) == 0x0000ffU && rgb(rest[crack_right]) == 0x0000ffU &&
                    rgb(rest[pane_pixel]) == 0xffff00U,
                message);
        // Hit: the crack's opaque half red, its clear half shows the clear
        // colour (texture alpha blends), and the pane is hidden.
        require(rgb(hit[crack_left]) == 0xff0000U && rgb(hit[crack_right]) == 0x0000ffU &&
                    rgb(hit[pane_pixel]) == 0x0000ffU,
                message);
        // Six batches each time (five cockpit batches and one damage batch):
        // no decal is drawn for the active crack.
        require(rest_batches == 6 && hit_batches == 6, message);
        require(reset == rest, "A reset left the cockpit damage batch shown");
    }
    {
        // 15. Damage batches under sun lighting, and the library picture rules.
        const CockpitQuad crack_piece{"cpit_crack01@crack01", {-4.5f, 2.f, 3}, {2, 0, 0},
                                      {0, 1.5f, 0}};
        const CockpitQuad pane_piece{"pane", {-4.5f, 3.6f, 3}, {2, 0, 0}, {0, 1, 0}};
        const std::string damage_marks =
            R"({"version":1,"glass":["glass"],"screens":[{"slot":0,"material":"screen0"}],)"
            R"("damage":[{"material":"cpit_crack01@crack01","piece":"crack01"},)"
            R"({"material":"pane","piece":"hcrack01"}]})";
        std::vector<std::uint16_t> colors = kColors;
        colors.push_back(0x07e0); // the crack piece's own texture: green
        colors.push_back(0xffe0); // the pane: yellow
        const auto damage_pack =
            write_pack(files, "damage15", {kFrame, kScreen0, kScreen1, kScreen5, kGlass,
                                           crack_piece, pane_piece},
                       colors, damage_marks);
        const auto crack_left = pixel_at(-4.f, 2.75f), pane_pixel = pixel_at(-3.5f, 4.1f);
        struct Frames {
            std::vector<std::uint32_t> rest, hit;
            bool enabled{};
        };
        const auto run = [&](const char *lighting, const char *azimuth,
                             cc_mw3_re::testing::DecalPictureReader reader) {
            auto renderer = make("partial", {binding_for(damage_pack)}, lighting, azimuth);
            cc_mw3_re::testing::set_decal_picture_reader(*renderer, std::move(reader));
            Walk walk;
            Tree tree(*renderer);
            Frames frames;
            zcls::node_set_active(tree.crack, 0);
            frames.rest = walk.render(*renderer, tree, 0, 255);
            zcls::node_set_active(tree.crack, 1);
            zcls::node_set_active(tree.pane, 0);
            frames.hit = walk.render(*renderer, tree, 0, 255);
            frames.enabled = renderer->wants_prepared_cockpit(tree.root);
            return frames;
        };
        const auto red_crack = [](const char *name, std::int32_t *width, std::int32_t *height,
                                  std::vector<std::uint32_t> *rgba) {
            if (std::string_view(name) != "cpit_crack01")
                return false;
            *width = *height = 8;
            rgba->assign(64, 0x000000ffU);
            for (unsigned y = 0; y < 8; ++y)
                for (unsigned x = 0; x < 4; ++x)
                    (*rgba)[y * 8 + x] = 0xff0000ffU;
            return true;
        };
        //     Unlit: the damage pixels do not change with the sun's direction
        //     (the lit frame batch does, case 8).
        const auto east = run("normal", "45", red_crack), west = run("normal", "225", red_crack);
        require(rgb(east.hit[crack_left]) == 0xff0000U &&
                    east.hit[crack_left] == west.hit[crack_left] &&
                    rgb(east.rest[pane_pixel]) == 0xffff00U &&
                    east.rest[pane_pixel] == west.rest[pane_pixel],
                "Cockpit damage batches were lit by the sun");
        //     An opaque library picture is not used (the pane keeps its own
        //     yellow), and a library picture that can't be made (here too
        //     wide to shrink) falls back to the batch's own green texture
        //     without disabling the cockpit.
        const auto fallback =
            run("off", "45", [](const char *name, std::int32_t *width, std::int32_t *height,
                                std::vector<std::uint32_t> *rgba) {
                if (std::string_view(name) == "pane") {
                    *width = *height = 4;
                    rgba->assign(16, 0xffff00ffU); // opaque magenta
                    return true;
                }
                if (std::string_view(name) == "cpit_crack01") {
                    *width = 70000;
                    *height = 1;
                    rgba->assign(70000, 0x800000ffU); // half-transparent red
                    return true;
                }
                return false;
            });
        char message[200];
        std::snprintf(message, sizeof message,
                      "Cockpit damage library fallbacks are wrong: pane %06x, crack %06x, "
                      "enabled %d",
                      unsigned(rgb(fallback.rest[pane_pixel])),
                      unsigned(rgb(fallback.hit[crack_left])), int(fallback.enabled));
        require(rgb(fallback.rest[pane_pixel]) == 0xffff00U &&
                    rgb(fallback.hit[crack_left]) == 0x00ff00U && fallback.enabled,
                message);
    }
}
