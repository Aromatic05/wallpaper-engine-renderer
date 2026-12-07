#include "ParticleEmitter.h"
#include "ParticleModify.h"
#include "utils/Algorism.h"
#include "utils/Logging.h"
#include "utils/Algorism.h"
#include "core/Random.hpp"

#include <Eigen/src/Core/Matrix.h>
#include <random>
#include <array>
#include <tuple>

using namespace wallpaper;

typedef std::function<Particle()> GenParticleOp;
typedef std::function<Particle()> SpwanOp;

namespace
{

inline std::tuple<u32, bool> FindLastParticle(std::span<const Particle> ps, u32 last) {
    for (u32 i = last; i < ps.size(); i++) {
        if (! ParticleModify::LifetimeOk(ps[i])) return { i, true };
    }
    return { 0, false };
}

inline u32 GetEmitNum(double& timer, float speed) {
    double emitDur = 1.0f / speed;
    if (emitDur > timer) return 0;
    u32 num = timer / emitDur;
    while (emitDur < timer) timer -= emitDur;
    if (timer < 0) timer = 0;
    return num;
}

inline u32 Emitt(std::vector<Particle>& particles, u32 num, u32 maxcount, bool sort,
                 SpwanOp Spwan) {
    u32  lastPartcle = 0;
    bool has_dead    = true;
    u32  i           = 0;

    for (i = 0; i < num; i++) {
        if (has_dead) {
            auto [r1, r2] = FindLastParticle(particles, lastPartcle);
            lastPartcle   = r1;
            has_dead      = r2;
        }
        if (has_dead) {
            particles[lastPartcle] = Spwan();

        } else {
            if (maxcount == particles.size()) break;
            particles.push_back(Spwan());
        }
    }

    if (sort) {
        // old << new << dead
        std::stable_sort(particles.begin(), particles.end(), [](const auto& a, const auto& b) {
            bool l_a = ParticleModify::LifetimeOk(a);
            bool l_b = ParticleModify::LifetimeOk(b);

            return (l_a && ! l_b) ||
                   (l_a && l_b && ! ParticleModify::IsNew(a) && ParticleModify::IsNew(b));
        });
    }

    return i + 1;
}

inline Particle Spwan(GenParticleOp gen, std::vector<ParticleInitOp>& inis,
                      const ParticleInitInfo& info) {
    auto particle = gen();
    particle.random = Random::get(0.0f, 1.0f);
    // Cherry_Blossoms_2.json relies on all initializers for one spawned particle seeing the same
    // control-point snapshot and sequence slot; otherwise the five cursor petals drift into noise.
    for (auto& el : inis) el(particle, info);
    return particle;
}

inline void ApplySign(Eigen::Vector3d& p, int32_t x, int32_t y, int32_t z) noexcept {
    if (x != 0) {
        p.x() = std::abs(p.x()) * (float)x;
    }
    if (y != 0) {
        p.y() = std::abs(p.y()) * (float)y;
    }
    if (z != 0) {
        p.z() = std::abs(p.z()) * (float)z;
    }
}
} // namespace

ParticleEmittOp ParticleBoxEmitterArgs::MakeEmittOp(ParticleBoxEmitterArgs a) {
    double timer { 0.0f };
    // Keep a per-emitter sequence counter so mapsequencearoundcontrolpoint repeats the authored
    // five slots even when particles are recycled or sorted by the trail renderer.
    uint64_t sequence { 0 };
    return [a, timer, sequence](std::vector<Particle>&       ps,
                                std::vector<ParticleInitOp>& inis,
                                std::span<const ParticleControlpoint> controlpoints,
                                u32                          maxcount,
                                double                       timepass,
                                const Particle*              event_parent) mutable {
        timer += timepass;
        auto GenBox = [&]() {
            Eigen::Vector3d pos;
            for (int32_t i = 0; i < 3; i++)
                pos[i] = algorism::lerp(Random::get(-1.0, 1.0), a.minDistance[i], a.maxDistance[i]);
            auto p = Particle();
            pos    = pos.cwiseProduct(Eigen::Vector3f { a.directions.data() }.cast<double>());
            ParticleModify::MoveTo(p, pos);
            ParticleModify::ChangeVelocity(p,
                                           Random::get(a.minSpeed, a.maxSpeed) * pos.normalized());

            Eigen::Vector3d origin = Eigen::Vector3f { a.orgin.data() }.cast<double>();
            if (a.controlpoint >= 0 && (usize)a.controlpoint < controlpoints.size()) {
                origin += controlpoints[(usize)a.controlpoint].offset;
            }
            ParticleModify::Move(p, origin);
            return p;
        };
        u32 emit_num = GetEmitNum(timer, a.emitSpeed);
        emit_num     = a.one_per_frame ? 1 : emit_num;
        emit_num     = a.instantaneous > 0 && ps.empty() ? a.instantaneous : emit_num;
        Emitt(ps, emit_num, maxcount, a.sort, [&]() {
            ParticleInitInfo init_info;
            init_info.duration      = 1.0f / a.emitSpeed;
            init_info.controlpoints = controlpoints;
            init_info.sequence      = sequence++;
            init_info.event_parent  = event_parent;
            return Spwan(GenBox, inis, init_info);
        });
    };
}

ParticleEmittOp ParticleSphereEmitterArgs::MakeEmittOp(ParticleSphereEmitterArgs a) {
    using namespace Eigen;
    double timer { 0.0f };
    // Cherry_Blossoms_2.json uses this sphere emitter. The sequence counter is intentionally tied to
    // the emitter instance, not to particle array indices, so each burst stays in the fixed 5-point
    // order expected by mapsequencearoundcontrolpoint.
    uint64_t sequence { 0 };
    return [a, timer, sequence](std::vector<Particle>&       ps,
                                std::vector<ParticleInitOp>& inis,
                                std::span<const ParticleControlpoint> controlpoints,
                                u32                          maxcount,
                                double                       timepass,
                                const Particle*              event_parent) mutable {
        timer += timepass;
        auto GenSphere = [&]() {
            auto   p = Particle();
            double r = algorism::lerp(
                std::pow(Random::get(0.0, 1.0), 1.0 / 3.0), a.minDistance, a.maxDistance);
            Eigen::Vector3d sp = r * algorism::GenSphereSurfaceNormal(
                                         [](double u, double o) {
                                             return Random::get<std::normal_distribution<>>(u, o);
                                         },
                                         Eigen::Vector3f { a.directions.data() }.cast<double>());
            ApplySign(sp, a.sign[0], a.sign[1], a.sign[2]);

            ParticleModify::MoveTo(p, sp);
            ParticleModify::ChangeVelocity(p,
                                           Random::get(a.minSpeed, a.maxSpeed) * sp.normalized());

            Eigen::Vector3d origin = Eigen::Vector3f { a.orgin.data() }.cast<double>();
            if (a.controlpoint >= 0 && (usize)a.controlpoint < controlpoints.size()) {
                origin += controlpoints[(usize)a.controlpoint].offset;
            }
            ParticleModify::Move(p, origin);
            return p;
        };
        u32 emit_num = GetEmitNum(timer, a.emitSpeed);
        emit_num     = a.one_per_frame ? 1 : emit_num;
        emit_num     = a.instantaneous > 0 && ps.empty() ? a.instantaneous : emit_num;
        Emitt(ps, emit_num, maxcount, a.sort, [&]() {
            ParticleInitInfo init_info;
            init_info.duration      = 1.0f / a.emitSpeed;
            init_info.controlpoints = controlpoints;
            init_info.sequence      = sequence++;
            init_info.event_parent  = event_parent;
            return Spwan(GenSphere, inis, init_info);
        });
    };
}

ParticleEmittOp ParticleLayerImageEmitterArgs::MakeEmittOp(ParticleLayerImageEmitterArgs a) {
    double   timer { 0.0 };
    uint64_t sequence { 0 };
    std::vector<Sample> valid_samples;
    valid_samples.reserve(a.samples.size());
    for (const auto& s : a.samples) {
        if (s.alpha >= a.alphaThreshold) valid_samples.push_back(s);
    }
    return [a = std::move(a), valid_samples = std::move(valid_samples), timer, sequence](
               std::vector<Particle>&                ps,
               std::vector<ParticleInitOp>&          inis,
               std::span<const ParticleControlpoint> controlpoints,
               u32                                   maxcount,
               double                                timepass,
               const Particle*                       event_parent) mutable {
        timer += timepass;
        auto GenLayerImage = [&]() {
            auto            p = Particle();
            Eigen::Vector3d pos { 0.0, 0.0, 0.0 };
            if (! valid_samples.empty()) {
                const usize idx = static_cast<usize>(
                    Random::get<u32>(0u, static_cast<u32>(valid_samples.size() - 1)));
                const auto& s = valid_samples[idx];
                pos           = { static_cast<double>(s.position[0]),
                                  static_cast<double>(s.position[1]),
                                  0.0 };
                if (a.inheritColor) {
                    ParticleModify::InitColor(p, s.color[0], s.color[1], s.color[2]);
                    ParticleModify::InitAlpha(p, s.alpha);
                }
            } else {
                pos.x() = Random::get(-0.5, 0.5) * static_cast<double>(a.size[0]);
                pos.y() = Random::get(-0.5, 0.5) * static_cast<double>(a.size[1]);
            }
            pos = pos.cwiseProduct(Eigen::Vector3f { a.directions.data() }.cast<double>());
            for (int axis = 0; axis < 3; ++axis) {
                pos[axis] += Random::get(static_cast<double>(a.randomOffsetMin[axis]),
                                         static_cast<double>(a.randomOffsetMax[axis]));
            }
            ParticleModify::MoveTo(p, pos);
            if (pos.squaredNorm() > 1e-9 && (a.minSpeed != 0.0f || a.maxSpeed != 0.0f)) {
                ParticleModify::ChangeVelocity(
                    p, Random::get(a.minSpeed, a.maxSpeed) * pos.normalized());
            }
            Eigen::Vector3d origin = Eigen::Vector3f { a.origin.data() }.cast<double>();
            if (a.controlpoint >= 0 && static_cast<usize>(a.controlpoint) < controlpoints.size()) {
                origin += controlpoints[static_cast<usize>(a.controlpoint)].offset;
            }
            ParticleModify::Move(p, origin);
            return p;
        };
        u32 emit_num = GetEmitNum(timer, a.emitSpeed);
        emit_num     = a.one_per_frame ? 1 : emit_num;
        emit_num     = a.instantaneous > 0 && ps.empty() ? a.instantaneous : emit_num;
        Emitt(ps, emit_num, maxcount, a.sort, [&]() {
            ParticleInitInfo init_info;
            init_info.duration      = a.emitSpeed > 0.0f ? (1.0 / a.emitSpeed) : 0.0;
            init_info.controlpoints = controlpoints;
            init_info.sequence      = sequence++;
            init_info.event_parent  = event_parent;
            return Spwan(GenLayerImage, inis, init_info);
        });
    };
}
