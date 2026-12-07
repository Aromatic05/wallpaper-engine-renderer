#pragma once
#include "Particle.h"

#include <vector>
#include <random>
#include <memory>
#include <functional>
#include <array>
#include <span>
#include <cstdint>

#include "core/Literals.hpp"

namespace wallpaper
{

struct ParticleControlpoint {
    bool            link_mouse { false };
    bool            worldspace { false };
    Eigen::Vector3d offset { 0, 0, 0 };
    Eigen::Vector3d base_offset { 0, 0, 0 };
};

struct ParticleInfo {
    std::span<Particle>                   particles;
    std::span<const ParticleControlpoint> controlpoints;
    Eigen::Matrix3d                       world_from_local_dir { Eigen::Matrix3d::Identity() };
    Eigen::Matrix3d                       local_from_world_dir { Eigen::Matrix3d::Identity() };
    bool                                  world_space { false };
    double                                time;
    double                                time_pass;
    const Particle*                       event_parent { nullptr };
};

struct ParticleInitInfo {
    // The cursor blossom in Cherry_Blossoms_2.json uses mapsequencearoundcontrolpoint, which needs
    // the live mouse-linked control point and a stable 0..4 spawn slot. Keep this context limited to
    // initializers so ordinary operators still receive the existing ParticleInfo path.
    double                                duration { 0.0 };
    std::span<const ParticleControlpoint> controlpoints;
    uint64_t                              sequence { 0 };
    const Particle*                       event_parent { nullptr };
};

using ParticleInitOp = std::function<void(Particle&, const ParticleInitInfo&)>;
// particle index lifetime-percent passTime
using ParticleOperatorOp = std::function<void(const ParticleInfo&)>;

using ParticleEmittOp =
    std::function<void(std::vector<Particle>&, std::vector<ParticleInitOp>&,
                       std::span<const ParticleControlpoint>, uint32_t maxcount, double timepass,
                       const Particle* event_parent)>;

struct ParticleBoxEmitterArgs {
    std::array<float, 3> directions;
    std::array<float, 3> minDistance;
    std::array<float, 3> maxDistance;
    float                emitSpeed;
    std::array<float, 3> orgin;
    i32                  controlpoint { 0 };
    bool                 one_per_frame;
    bool                 sort;
    u32                  instantaneous;
    float                minSpeed;
    float                maxSpeed;

    static ParticleEmittOp MakeEmittOp(ParticleBoxEmitterArgs);
};

struct ParticleSphereEmitterArgs {
    std::array<float, 3>   directions;
    float                  minDistance;
    float                  maxDistance;
    float                  emitSpeed;
    std::array<float, 3>   orgin;
    i32                    controlpoint { 0 };
    std::array<int32_t, 3> sign;
    bool                   one_per_frame;
    bool                   sort;
    u32                    instantaneous;
    float                  minSpeed;
    float                  maxSpeed;

    static ParticleEmittOp MakeEmittOp(ParticleSphereEmitterArgs);
};

struct ParticleLayerImageEmitterArgs {
    struct Sample {
        std::array<float, 2> position { 0.0f, 0.0f };
        std::array<float, 3> color { 1.0f, 1.0f, 1.0f };
        float                alpha { 1.0f };
    };
    std::array<float, 3> directions { 1.0f, 1.0f, 0.0f };
    std::array<float, 2> size { 256.0f, 256.0f };
    std::array<float, 3> origin { 0.0f, 0.0f, 0.0f };
    std::array<float, 3> randomOffsetMin { 0.0f, 0.0f, 0.0f };
    std::array<float, 3> randomOffsetMax { 0.0f, 0.0f, 0.0f };
    float                emitSpeed { 5.0f };
    float                alphaThreshold { 0.1f };
    i32                  controlpoint { 0 };
    bool                 one_per_frame { false };
    bool                 sort { false };
    bool                 inheritColor { true };
    u32                  instantaneous { 0 };
    float                minSpeed { 0.0f };
    float                maxSpeed { 0.0f };
    std::vector<Sample>  samples;

    static ParticleEmittOp MakeEmittOp(ParticleLayerImageEmitterArgs);
};

} // namespace wallpaper
