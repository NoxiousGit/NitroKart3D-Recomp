#pragma once

#include <array>
#include <cstdint>
#include <filesystem>
#include <vector>

namespace fuse_override {

using Vec3 = std::array<float, 3>;
using SourceId = std::array<std::uint8_t, 32>;
using SkinMatrix = std::array<float, 12>; // Row-major mesh-space rigid affine transform.

struct Bounds {
    Vec3 minimum, maximum;
};

struct SourceVisual {
    SourceId identity; // Verified original model and rig identity.
    std::uint16_t bones, materials;
};

struct DrawVertex {
    Vec3 position, normal;
    std::array<float, 2> uv;
};

struct DrawBatch {
    std::uint16_t material;
    std::uint32_t first, count;
};

struct VisualMesh {
    std::vector<DrawVertex> vertices;
    std::vector<std::uint16_t> indices;
    std::vector<DrawBatch> batches;
};

class ModelVisualOverride {
public:
    void fitPilot(float factor, const Vec3& pivot) {
        for (auto& v : bindVertices_)
            for (unsigned i=0; i<3; ++i)
                v.position[i] = pivot[i]+factor*(v.position[i]-pivot[i]);
    }
    // Decode a local, preprocessed visual asset. A failed load preserves the prior
    // asset, and callers explicitly choose whether to attempt a visual override.
    bool load(const std::filesystem::path& path, const SourceVisual& source);
    bool load(const std::uint8_t* data, std::size_t size, const SourceVisual& source);
    const VisualMesh& loaded_mesh() const { return posed_; }
    // The guest supplies only a read-only snapshot of its evaluated pose.
    // The returned mesh is owned by this instance and is valid until the next call.
    const VisualMesh* render(const SourceVisual& source, const std::vector<SkinMatrix>& pose,
                             const Bounds& originalBounds, bool enabled, bool allowOutsideBounds = false,
                             bool useNormals = true, bool keepOpposingNormals = false);

private:
    struct Skin {
        std::array<std::uint16_t, 4> bones, weights;
    };

    SourceVisual source_{};
    std::vector<DrawVertex> bindVertices_;
    std::vector<Skin> skin_;
    VisualMesh posed_;
};

} // namespace fuse_override
