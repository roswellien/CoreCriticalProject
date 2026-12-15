#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <utility>
#include <vector>

namespace mw34::skinning {

// std430 rows, in the donor's retargeted space. Normals use inverse transpose,
// with no translation; the shader normalizes before the outer model transform.
struct alignas(16) Bone {
    std::array<float, 12> world{}, normal{};
};
static_assert(sizeof(Bone) == 96 && alignof(Bone) == 16);

struct Palette {
    std::vector<Bone> current, previous;
};

// A draw can occur in several views/packets per presentation. Only a frame
// boundary advances history; an absent draw starts without artificial motion.
class History {
  public:
    void next_frame() {
        ++frame_;
        for (auto it = draws_.begin(); it != draws_.end();) {
            if (frame_ - it->second.frame > 1)
                it = draws_.erase(it);
            else
                ++it;
        }
    }
    void clear() { draws_.clear(); }
    std::shared_ptr<const Palette> retain(std::uintptr_t node, std::uintptr_t batch,
                                          const std::vector<Bone> &bones) {
        // Node and batch addresses identify history today. Use a stable key
        // before motion vectors consume previous (addresses can be reused).
        auto &draw = draws_[{node, batch}];
        auto palette = std::make_shared<Palette>();
        palette->current = bones;
        if (!draw.palette || draw.palette->current.size() != bones.size())
            palette->previous = bones;
        else if (draw.frame == frame_)
            palette->previous = draw.palette->previous;
        else
            palette->previous = draw.palette->current;
        draw = {frame_, palette};
        return palette;
    }

  private:
    struct Draw {
        std::uint64_t frame{};
        std::shared_ptr<const Palette> palette;
    };
    std::uint64_t frame_{};
    std::map<std::pair<std::uintptr_t, std::uintptr_t>, Draw> draws_;
};

} // namespace mw34::skinning
