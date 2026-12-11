#include "WPParticleParser.hpp"
#include "particle/ParticleEmitter.h"
#include "particle/ParticleModify.h"
#include "particle/ParticleSystem.h"
#include <random>
#include <memory>
#include <algorithm>
#include <cmath>
#include <numbers>

#include <Eigen/Dense>
#include <Eigen/Geometry>

#include "utils/Logging.h"
#include "utils/Algorism.h"
#include "core/Random.hpp"

using namespace wallpaper;
using namespace Eigen;
namespace PM = ParticleModify;

namespace
{

// Keep a tiny dead-zone around the force center so particles exactly under the
// mouse/control point do not generate an undefined normalized direction.
constexpr double kControlPointForceMinDistance = 0.0001;
constexpr double kParticleDirectionMinVectorLengthSquared = 1e-12;

inline bool IsFiniteNonZeroVector(const Vector3d& value) {
    return std::isfinite(value.x()) && std::isfinite(value.y()) && std::isfinite(value.z()) &&
           value.squaredNorm() > kParticleDirectionMinVectorLengthSquared;
}

inline Vector3d NormalizeOr(const Vector3d& value, const Vector3d& fallback) {
    // Cherry_Blossoms_2.json uses the default vortex axis, but malformed axis data must still avoid
    // NaN tangents in the same code path when the current wallpaper's vortex operator runs.
    if (IsFiniteNonZeroVector(value)) return value.normalized();
    return fallback;
}

inline uint64_t MapSequenceSlotCount(float authored_count) {
    // The current cursor blossom authors count=5. Clamp only invalid values so the sequence modulo
    // never divides by zero while preserving the exact five authored directions.
    if (! std::isfinite(authored_count)) return 1;
    const long long rounded = std::llround(std::abs(static_cast<double>(authored_count)));
    return rounded <= 0 ? 1 : static_cast<uint64_t>(rounded);
}

inline void Color(Particle& p, const std::array<float, 3> min, const std::array<float, 3> max) {
    double               random = Random::get(0.0, 1.0);
    std::array<float, 3> result;
    for (int32_t i = 0; i < 3; i++) {
        result[i] = (float)algorism::lerp(random, min[i], max[i]);
    }
    PM::InitColor(p, result[0], result[1], result[2]);
}

inline Vector3d GenRandomVec3(const std::array<float, 3>& min, const std::array<float, 3>& max) {
    Vector3d result(3);
    for (int32_t i = 0; i < 3; i++) {
        result[i] = Random::get(min[i], max[i]);
    }
    return result;
}

inline std::array<double, 3> HsvToRgb(double h, double s, double v) {
    // Accept either [0, 1] or [0, 360] hue conventions.
    if (h > 1.0 || h < 0.0) {
        h = std::fmod(h / 360.0, 1.0);
        if (h < 0.0) h += 1.0;
    }
    s = std::clamp(s, 0.0, 1.0);
    v = std::clamp(v, 0.0, 1.0);

    const double sector = h * 6.0;
    const int    i      = static_cast<int>(std::floor(sector)) % 6;
    const double f      = sector - std::floor(sector);
    const double p      = v * (1.0 - s);
    const double q      = v * (1.0 - f * s);
    const double t      = v * (1.0 - (1.0 - f) * s);

    switch (i) {
    case 0: return { v, t, p };
    case 1: return { q, v, p };
    case 2: return { p, v, t };
    case 3: return { p, q, v };
    case 4: return { t, p, v };
    default: return { v, p, q };
    }
}

enum class SequenceLimitBehavior {
    Repeat,
    Mirror,
    Clamp,
};

inline SequenceLimitBehavior ParseSequenceLimitBehavior(const nlohmann::json& j) {
    std::string mode;
    GET_JSON_NAME_VALUE_NOWARN(j, "limitbehavior", mode);
    if (mode == "mirror") return SequenceLimitBehavior::Mirror;
    if (mode == "clamp") return SequenceLimitBehavior::Clamp;
    return SequenceLimitBehavior::Repeat;
}

inline uint64_t ResolveSequenceIndex(uint64_t sequence, uint64_t count,
                                     SequenceLimitBehavior behavior) {
    if (count <= 1) return 0;
    switch (behavior) {
    case SequenceLimitBehavior::Clamp: return std::min(sequence, count - 1);
    case SequenceLimitBehavior::Mirror: {
        const uint64_t period = (count - 1) * 2;
        const uint64_t pos    = sequence % period;
        return pos < count ? pos : (period - pos);
    }
    case SequenceLimitBehavior::Repeat:
    default: return sequence % count;
    }
}

enum class CollisionBehavior {
    Bounce,
    Stop,
    Delete,
    Wrap,
};

inline CollisionBehavior ParseCollisionBehavior(const nlohmann::json& j) {
    std::string behavior;
    GET_JSON_NAME_VALUE_NOWARN(j, "behavior", behavior);
    if (behavior == "stop") return CollisionBehavior::Stop;
    if (behavior == "delete" || behavior == "destroy") return CollisionBehavior::Delete;
    if (behavior == "wrap") return CollisionBehavior::Wrap;
    return CollisionBehavior::Bounce;
}

inline void ApplySurfaceCollisionResponse(Particle& p, const Vector3d& normal, double bounce,
                                          double friction, CollisionBehavior behavior) {
    if (behavior == CollisionBehavior::Delete) {
        p.lifetime = 0.0f;
        return;
    }
    if (behavior == CollisionBehavior::Stop) {
        PM::InitVelocity(p, Vector3d::Zero());
        return;
    }
    Vector3d     vel     = PM::GetVelocity(p).cast<double>();
    const double v_dot_n = vel.dot(normal);
    if (v_dot_n < 0.0) {
        const Vector3d v_normal  = normal * v_dot_n;
        const Vector3d v_tangent = vel - v_normal;
        const double   tang_keep = std::clamp(1.0 - friction, 0.0, 1.0);
        vel                      = v_tangent * tang_keep - v_normal * std::max(0.0, bounce);
        PM::InitVelocity(p, vel);
    }
}

enum class RemapChannel {
    Lifetime,
    Size,
    Alpha,
    Speed,
    PositionX,
    PositionY,
    PositionZ,
    ColorR,
    ColorG,
    ColorB,
};

enum class RemapOperation {
    Replace,
    Multiply,
    Add,
};

struct RemapSpec {
    RemapChannel   source { RemapChannel::Lifetime };
    RemapChannel   target { RemapChannel::Alpha };
    float          source_min { 0.0f };
    float          source_max { 1.0f };
    float          target_min { 0.0f };
    float          target_max { 1.0f };
    bool           clamp { true };
    RemapOperation operation { RemapOperation::Replace };

    static RemapChannel ParseChannel(std::string_view name, RemapChannel fallback) {
        if (name == "lifetime" || name == "age") return RemapChannel::Lifetime;
        if (name == "size" || name == "radius") return RemapChannel::Size;
        if (name == "alpha" || name == "opacity") return RemapChannel::Alpha;
        if (name == "speed" || name == "velocity") return RemapChannel::Speed;
        if (name == "positionx" || name == "x") return RemapChannel::PositionX;
        if (name == "positiony" || name == "y") return RemapChannel::PositionY;
        if (name == "positionz" || name == "z") return RemapChannel::PositionZ;
        if (name == "colorr" || name == "r") return RemapChannel::ColorR;
        if (name == "colorg" || name == "g") return RemapChannel::ColorG;
        if (name == "colorb" || name == "b") return RemapChannel::ColorB;
        return fallback;
    }

    static RemapSpec ReadFromJson(const nlohmann::json& j) {
        RemapSpec   spec;
        std::string src_name, dst_name, op_name;
        GET_JSON_NAME_VALUE_NOWARN(j, "source", src_name);
        GET_JSON_NAME_VALUE_NOWARN(j, "target", dst_name);
        GET_JSON_NAME_VALUE_NOWARN(j, "operation", op_name);
        GET_JSON_NAME_VALUE_NOWARN(j, "sourcemin", spec.source_min);
        GET_JSON_NAME_VALUE_NOWARN(j, "sourcemax", spec.source_max);
        GET_JSON_NAME_VALUE_NOWARN(j, "targetmin", spec.target_min);
        GET_JSON_NAME_VALUE_NOWARN(j, "targetmax", spec.target_max);
        GET_JSON_NAME_VALUE_NOWARN(j, "clamp", spec.clamp);
        spec.source = ParseChannel(src_name, RemapChannel::Lifetime);
        spec.target = ParseChannel(dst_name, RemapChannel::Alpha);
        if (op_name == "multiply") spec.operation = RemapOperation::Multiply;
        else if (op_name == "add") spec.operation = RemapOperation::Add;
        return spec;
    }
};

inline double ReadParticleChannel(const Particle& p, RemapChannel ch, bool init_stage) {
    switch (ch) {
    case RemapChannel::Lifetime: return init_stage ? p.init.lifetime : PM::LifetimePos(p);
    case RemapChannel::Size: return p.size;
    case RemapChannel::Alpha: return p.alpha;
    case RemapChannel::Speed: return PM::GetVelocity(p).cast<double>().norm();
    case RemapChannel::PositionX: return p.position.x();
    case RemapChannel::PositionY: return p.position.y();
    case RemapChannel::PositionZ: return p.position.z();
    case RemapChannel::ColorR: return p.color.x();
    case RemapChannel::ColorG: return p.color.y();
    case RemapChannel::ColorB: return p.color.z();
    }
    return 0.0;
}

inline void ApplyParticleRemap(Particle& p, const RemapSpec& spec, bool init_stage) {
    const double src_val  = ReadParticleChannel(p, spec.source, init_stage);
    const double src_span = static_cast<double>(spec.source_max) - static_cast<double>(spec.source_min);
    double       t        = std::abs(src_span) > 1e-9
                                ? (src_val - static_cast<double>(spec.source_min)) / src_span
                                : 0.0;
    if (spec.clamp) t = std::clamp(t, 0.0, 1.0);
    const double mapped = algorism::lerp(t, spec.target_min, spec.target_max);

    auto combine = [op = spec.operation, mapped](double current) {
        switch (op) {
        case RemapOperation::Multiply: return current * mapped;
        case RemapOperation::Add: return current + mapped;
        case RemapOperation::Replace:
        default: return mapped;
        }
    };

    switch (spec.target) {
    case RemapChannel::Lifetime:
        if (init_stage) PM::InitLifetime(p, static_cast<float>(std::max(0.0, combine(p.lifetime))));
        else p.lifetime = static_cast<float>(std::max(0.0, combine(p.lifetime)));
        break;
    case RemapChannel::Size: {
        const double v = std::max(0.0, combine(p.size));
        if (init_stage) PM::InitSize(p, v);
        else p.size = static_cast<float>(v);
        break;
    }
    case RemapChannel::Alpha: {
        const double v = std::clamp(combine(p.alpha), 0.0, 1.0);
        if (init_stage) PM::InitAlpha(p, v);
        else p.alpha = static_cast<float>(v);
        break;
    }
    case RemapChannel::Speed: {
        const Vector3d vel   = PM::GetVelocity(p).cast<double>();
        const double   speed = vel.norm();
        if (speed > kControlPointForceMinDistance) {
            PM::InitVelocity(p, vel * (std::max(0.0, combine(speed)) / speed));
        }
        break;
    }
    case RemapChannel::PositionX: p.position.x() = static_cast<float>(combine(p.position.x())); break;
    case RemapChannel::PositionY: p.position.y() = static_cast<float>(combine(p.position.y())); break;
    case RemapChannel::PositionZ: p.position.z() = static_cast<float>(combine(p.position.z())); break;
    case RemapChannel::ColorR:
        p.color.x() = static_cast<float>(std::clamp(combine(p.color.x()), 0.0, 1.0));
        if (init_stage) p.init.color.x() = p.color.x();
        break;
    case RemapChannel::ColorG:
        p.color.y() = static_cast<float>(std::clamp(combine(p.color.y()), 0.0, 1.0));
        if (init_stage) p.init.color.y() = p.color.y();
        break;
    case RemapChannel::ColorB:
        p.color.z() = static_cast<float>(std::clamp(combine(p.color.z()), 0.0, 1.0));
        if (init_stage) p.init.color.z() = p.color.z();
        break;
    }
}

enum class InheritEventTarget {
    Color,
    Alpha,
    Size,
    Velocity,
    Rotation,
    Lifetime,
};

struct InheritEventSpec {
    InheritEventTarget target { InheritEventTarget::Color };
    RemapOperation     operation { RemapOperation::Replace };
    float              scale { 1.0f };

    static InheritEventSpec ReadFromJson(const nlohmann::json& j) {
        InheritEventSpec spec;
        std::string      op_name, channel_name;
        GET_JSON_NAME_VALUE_NOWARN(j, "operation", op_name);
        GET_JSON_NAME_VALUE_NOWARN(j, "channel", channel_name);
        if (channel_name.empty()) GET_JSON_NAME_VALUE_NOWARN(j, "value", channel_name);
        if (channel_name.empty()) GET_JSON_NAME_VALUE_NOWARN(j, "target", channel_name);
        GET_JSON_NAME_VALUE_NOWARN(j, "scale", spec.scale);
        if (j.contains("factor")) GET_JSON_NAME_VALUE_NOWARN(j, "factor", spec.scale);
        if (j.contains("multiplier")) GET_JSON_NAME_VALUE_NOWARN(j, "multiplier", spec.scale);

        auto parse_target = [](std::string_view s, InheritEventTarget fallback) {
            if (s.find("color") != std::string_view::npos) return InheritEventTarget::Color;
            if (s.find("alpha") != std::string_view::npos || s.find("opacity") != std::string_view::npos)
                return InheritEventTarget::Alpha;
            if (s.find("size") != std::string_view::npos || s.find("radius") != std::string_view::npos)
                return InheritEventTarget::Size;
            if (s.find("velocity") != std::string_view::npos || s.find("speed") != std::string_view::npos)
                return InheritEventTarget::Velocity;
            if (s.find("rotation") != std::string_view::npos || s.find("angle") != std::string_view::npos)
                return InheritEventTarget::Rotation;
            if (s.find("lifetime") != std::string_view::npos || s.find("life") != std::string_view::npos)
                return InheritEventTarget::Lifetime;
            return fallback;
        };

        if (! channel_name.empty()) {
            spec.target = parse_target(channel_name, InheritEventTarget::Color);
        } else if (! op_name.empty()) {
            spec.target = parse_target(op_name, InheritEventTarget::Color);
        }

        if (op_name.find("multiply") != std::string::npos || op_name.find("mul") != std::string::npos) {
            spec.operation = RemapOperation::Multiply;
        } else if (op_name.find("add") != std::string::npos) {
            spec.operation = RemapOperation::Add;
        } else {
            spec.operation = RemapOperation::Replace;
        }
        return spec;
    }
};

inline void ApplyInheritFromEvent(Particle& p, const Particle& parent, const InheritEventSpec& spec,
                                  bool init_stage) {
    const double scale = static_cast<double>(spec.scale);
    auto combine_scalar = [op = spec.operation](double current, double incoming) {
        switch (op) {
        case RemapOperation::Multiply: return current * incoming;
        case RemapOperation::Add: return current + incoming;
        case RemapOperation::Replace:
        default: return incoming;
        }
    };

    switch (spec.target) {
    case InheritEventTarget::Color: {
        const Vector3d src = parent.color.cast<double>() * scale;
        Vector3d       dst = p.color.cast<double>();
        if (spec.operation == RemapOperation::Multiply) dst = dst.cwiseProduct(src);
        else if (spec.operation == RemapOperation::Add) dst += src;
        else dst = src;
        dst = dst.cwiseMax(0.0).cwiseMin(1.0);
        if (init_stage) PM::InitColor(p, dst.x(), dst.y(), dst.z());
        else p.color = dst.cast<float>();
        break;
    }
    case InheritEventTarget::Alpha: {
        const double v = std::clamp(combine_scalar(p.alpha, parent.alpha * scale), 0.0, 1.0);
        if (init_stage) PM::InitAlpha(p, v);
        else p.alpha = static_cast<float>(v);
        break;
    }
    case InheritEventTarget::Size: {
        const double v = std::max(0.0, combine_scalar(p.size, parent.size * scale));
        if (init_stage) PM::InitSize(p, v);
        else p.size = static_cast<float>(v);
        break;
    }
    case InheritEventTarget::Velocity: {
        const Vector3d src = parent.velocity.cast<double>() * scale;
        Vector3d       dst = p.velocity.cast<double>();
        if (spec.operation == RemapOperation::Multiply) dst = dst.cwiseProduct(src);
        else if (spec.operation == RemapOperation::Add) dst += src;
        else dst = src;
        PM::InitVelocity(p, dst);
        break;
    }
    case InheritEventTarget::Rotation: {
        const Vector3d src = parent.rotation.cast<double>() * scale;
        Vector3d       dst = p.rotation.cast<double>();
        if (spec.operation == RemapOperation::Multiply) dst = dst.cwiseProduct(src);
        else if (spec.operation == RemapOperation::Add) dst += src;
        else dst = src;
        p.rotation = dst.cast<float>();
        break;
    }
    case InheritEventTarget::Lifetime: {
        const double src = (init_stage ? parent.init.lifetime : parent.lifetime) * scale;
        const double v   = std::max(0.0, combine_scalar(p.lifetime, src));
        if (init_stage) PM::InitLifetime(p, static_cast<float>(v));
        else p.lifetime = static_cast<float>(v);
        break;
    }
    }
}

} // namespace

struct SingleRandom {
    float       min { 0.0f };
    float       max { 0.0f };
    float       exponent { 1.0f };
    static void ReadFromJson(const nlohmann::json& j, SingleRandom& r) {
        GET_JSON_NAME_VALUE_NOWARN(j, "min", r.min);
        GET_JSON_NAME_VALUE_NOWARN(j, "max", r.max);
        GET_JSON_NAME_VALUE_NOWARN(j, "exponent", r.exponent);
    };
};
struct VecRandom {
    std::array<float, 3> min { 0.0f, 0.0f, 0.0f };
    std::array<float, 3> max { 0.0f, 0.0f, 0.0f };
    float                exponent { 1.0f };

    static void ReadFromJson(const nlohmann::json& j, VecRandom& r) {
        GET_JSON_NAME_VALUE_NOWARN(j, "min", r.min);
        GET_JSON_NAME_VALUE_NOWARN(j, "max", r.max);
    };
};
struct TurbulentRandom {
    float  scale { 1.0f };
    double timescale { 1.0f };
    float  offset { 0.0f };
    float  speedmin { 100.0f };
    float  speedmax { 250.0f };
    float  phasemin { 0.0f };
    float  phasemax { 0.1f };

    std::array<float, 3> forward { 0.0f, 1.0f, 0.0f }; // x y z
    std::array<float, 3> right { 0.0f, 0.0f, 1.0f };
    std::array<float, 3> up { 1.0f, 0.0f, 0.0f };

    static void ReadFromJson(const nlohmann::json& j, TurbulentRandom& r) {
        GET_JSON_NAME_VALUE_NOWARN(j, "scale", r.scale);
        GET_JSON_NAME_VALUE_NOWARN(j, "timescale", r.timescale);
        GET_JSON_NAME_VALUE_NOWARN(j, "offset", r.offset);
        GET_JSON_NAME_VALUE_NOWARN(j, "speedmin", r.speedmin);
        GET_JSON_NAME_VALUE_NOWARN(j, "speedmax", r.speedmax);
        GET_JSON_NAME_VALUE_NOWARN(j, "phasemin", r.phasemin);
        GET_JSON_NAME_VALUE_NOWARN(j, "phasemax", r.phasemax);
        GET_JSON_NAME_VALUE_NOWARN(j, "forward", r.forward);
        GET_JSON_NAME_VALUE_NOWARN(j, "right", r.right);
        GET_JSON_NAME_VALUE_NOWARN(j, "up", r.up);
    };
};

struct MapSequenceAroundControlPoint {
    i32                  controlpoint { 0 };
    float                count { 1.0f };
    std::array<float, 3> speedmin { 0.0f, 0.0f, 0.0f };
    std::array<float, 3> speedmax { 100.0f, 100.0f, 100.0f };

    static auto ReadFromJson(const nlohmann::json& j) {
        MapSequenceAroundControlPoint v;
        GET_JSON_NAME_VALUE_NOWARN(j, "controlpoint", v.controlpoint);
        if (v.controlpoint < 0) {
            LOG_ERROR("wrong contropoint index %d", v.controlpoint);
            v.controlpoint = 0;
        } else if (v.controlpoint >= 8) {
            LOG_ERROR("wrong contropoint index %d", v.controlpoint);
            v.controlpoint %= 8;
        }

        GET_JSON_NAME_VALUE_NOWARN(j, "count", v.count);
        // Match linux-wallpaperengine's parser surface for the current Cherry_Blossoms_2.json path:
        // controlpoint/count plus speedmin/speedmax. Do not invent extra axis or offset handling here.
        GET_JSON_NAME_VALUE_NOWARN(j, "speedmin", v.speedmin);
        GET_JSON_NAME_VALUE_NOWARN(j, "speedmax", v.speedmax);
        return v;
    }
};

template<std::size_t N>
std::array<float, N> mapVertex(const std::array<float, N>& v, float (*oper)(float)) {
    std::array<float, N> result;
    std::transform(v.begin(), v.end(), result.begin(), oper);
    return result;
};

ParticleInitOp WPParticleParser::genParticleInitOp(const nlohmann::json& wpj) {
    using namespace std::placeholders;
    do {
        if (! wpj.contains("name")) break;
        std::string name;
        GET_JSON_NAME_VALUE(wpj, "name", name);

        if (name == "colorrandom") {
            VecRandom r;
            r.min = { 0.0f, 0.0f, 0.0f };
            r.max = { 255.0f, 255.0f, 255.0f };
            VecRandom::ReadFromJson(wpj, r);

            return [=](Particle& p, const ParticleInitInfo&) {
                Color(p,
                      mapVertex(r.min,
                                [](float x) {
                                    return x / 255.0f;
                                }),
                      mapVertex(r.max, [](float x) {
                          return x / 255.0f;
                      }));
            };
        } else if (name == "lifetimerandom") {
            SingleRandom r = { 0.0f, 1.0f };
            SingleRandom::ReadFromJson(wpj, r);
            return [=](Particle& p, const ParticleInitInfo&) {
                PM::InitLifetime(p, Random::get(r.min, r.max));
            };
        } else if (name == "sizerandom") {
            SingleRandom r = { 0.0f, 20.0f };
            SingleRandom::ReadFromJson(wpj, r);
            // Wallpaper Engine biases the random size by the authored exponent, so a scene that
            // asks for 75..100 with exponent 30 gets almost every drop at 75 while a plain uniform
            // range spreads them to 100. Ignoring it made rain quads noticeably larger.
            return [=](Particle& p, const ParticleInitInfo&) {
                const double t = std::pow(Random::get(0.0f, 1.0f), r.exponent);
                PM::InitSize(p, r.min + t * (r.max - r.min));
            };
        } else if (name == "alpharandom") {
            SingleRandom r = { 0.05f, 1.0f };
            SingleRandom::ReadFromJson(wpj, r);
            return [=](Particle& p, const ParticleInitInfo&) {
                PM::InitAlpha(p, Random::get(r.min, r.max));
            };
        } else if (name == "velocityrandom") {
            VecRandom r;
            r.min[0] = r.min[1] = -32.0f;
            r.max[0] = r.max[1] = 32.0f;
            VecRandom::ReadFromJson(wpj, r);
            return [=](Particle& p, const ParticleInitInfo&) {
                auto result = GenRandomVec3(r.min, r.max);
                PM::ChangeVelocity(p, result[0], result[1], result[2]);
            };
        } else if (name == "rotationrandom") {
            VecRandom r;
            r.max[2] = 2 * M_PI;
            VecRandom::ReadFromJson(wpj, r);
            return [=](Particle& p, const ParticleInitInfo&) {
                auto result = GenRandomVec3(r.min, r.max);
                PM::ChangeRotation(p, result[0], result[1], result[2]);
            };
        } else if (name == "angularvelocityrandom") {
            VecRandom r;
            r.min[2] = -5.0f;
            r.max[2] = 5.0f;
            VecRandom::ReadFromJson(wpj, r);
            return [=](Particle& p, const ParticleInitInfo&) {
                auto result = GenRandomVec3(r.min, r.max);
                PM::ChangeAngularVelocity(p, result[0], result[1], result[2]);
            };
        } else if (name == "mapsequencearoundcontrolpoint") {
            MapSequenceAroundControlPoint m = MapSequenceAroundControlPoint::ReadFromJson(wpj);
            return [=](Particle& p, const ParticleInitInfo& info) {
                Vector3d center = Vector3d::Zero();
                if (m.controlpoint >= 0 &&
                    static_cast<usize>(m.controlpoint) < info.controlpoints.size()) {
                    center = info.controlpoints[static_cast<usize>(m.controlpoint)].offset;
                }

                const uint64_t count = MapSequenceSlotCount(m.count);
                const uint64_t slot  = info.sequence % count;
                const double   angle = static_cast<double>(slot) * (2.0 * M_PI / count);

                // linux-wallpaperengine starts each sequenced blossom petal at the mouse-linked
                // control point. The five-point star is produced by the deterministic slot velocity
                // plus this particle's later attract/vortex operators, not by the sphere emitter's
                // random radius.
                PM::MoveTo(p, center);

                Vector3d local_speed = GenRandomVec3(m.speedmin, m.speedmax);
                // Cherry_Blossoms_2.json authors speed as "0 100 0". Match linux-wallpaperengine:
                // flip local Y, then apply its GLM column-major mat3(cos,-sin,0, sin,cos,0, 0,0,1)
                // result. This gives five fixed movement directions instead of random petal motion.
                local_speed.y() = -local_speed.y();
                const double cos_angle = std::cos(angle);
                const double sin_angle = std::sin(angle);
                const Vector3d world_speed {
                    local_speed.x() * cos_angle + local_speed.y() * sin_angle,
                    -local_speed.x() * sin_angle + local_speed.y() * cos_angle,
                    local_speed.z(),
                };
                PM::InitVelocity(p, world_speed);

                const double render_angle = Random::get(0.0, 2.0 * M_PI);
                const Vector3d render_direction { std::cos(render_angle), std::sin(render_angle), 0.0 };
                const double   render_speed = std::max(1.0, world_speed.norm());
                // This is the user's requested random petal facing, not random movement direction.
                // The physics velocity above remains in the authored five-slot sequence while the
                // spritetrail shader receives a separate visual axis.
                PM::InitRenderVelocity(p, render_direction * render_speed);
                PM::ChangeRotation(p, 0.0, 0.0, render_angle);
            };
        } else if (name == "turbulentvelocityrandom") {
            // to do
            TurbulentRandom r;
            TurbulentRandom::ReadFromJson(wpj, r);
            Vector3f forward(r.forward.data());
            Vector3f right(r.right.data());
            Vector3f pos = GenRandomVec3({ 0, 0, 0 }, { 10.0f, 10.0f, 10.0f }).cast<float>();
            return [=](Particle& p, const ParticleInitInfo& info) mutable {
                double duration = info.duration;
                float speed = Random::get(r.speedmin, r.speedmax);
                if (duration > 10.0f) {
                    pos[0] += speed;
                    duration = 0.0f;
                }
                Vector3f result;
                do {
                    result = algorism::CurlNoise(pos.cast<double>()).cast<float>().normalized();
                    pos += result * 0.005f / r.timescale;
                    duration -= 0.01f;
                } while (duration > 0.01f);
                // limit direction
                {
                    double c     = result.dot(forward) / (result.norm() * forward.norm());
                    float  a     = std::acos(c) / M_PI;
                    float  scale = r.scale / 2.0f;
                    if (a > scale) {
                        auto axis = result.cross(forward).normalized();
                        result    = AngleAxisf((a - a * scale) * M_PI, axis) * result;
                    }
                }
                // offset
                result = AngleAxisf(r.offset, right) * result;
                result *= speed;
                PM::ChangeVelocity(p, result[0], result[1], result[2]);
            };
        } else if (name == "hsvcolorrandom") {
            VecRandom r;
            r.min = { 0.0f, 0.0f, 0.0f };
            r.max = { 1.0f, 1.0f, 1.0f };
            VecRandom::ReadFromJson(wpj, r);
            return [=](Particle& p, const ParticleInitInfo&) {
                const double th  = std::pow(Random::get(0.0, 1.0), static_cast<double>(r.exponent));
                const double ts  = std::pow(Random::get(0.0, 1.0), static_cast<double>(r.exponent));
                const double tv  = std::pow(Random::get(0.0, 1.0), static_cast<double>(r.exponent));
                const double h   = algorism::lerp(th, r.min[0], r.max[0]);
                const double s   = algorism::lerp(ts, r.min[1], r.max[1]);
                const double v   = algorism::lerp(tv, r.min[2], r.max[2]);
                const auto   rgb = HsvToRgb(h, s, v);
                PM::InitColor(p, rgb[0], rgb[1], rgb[2]);
            };
        } else if (name == "colorlist") {
            std::vector<std::array<float, 3>> colors;
            bool                              random_pick { true };
            GET_JSON_NAME_VALUE_NOWARN(wpj, "random", random_pick);
            if (wpj.contains("colors") && wpj.at("colors").is_array()) {
                for (const auto& entry : wpj.at("colors")) {
                    std::array<float, 3> c { 255.0f, 255.0f, 255.0f };
                    if (entry.is_object() && entry.contains("value")) {
                        GET_JSON_NAME_VALUE_NOWARN(entry, "value", c);
                    } else if (entry.is_string() || entry.is_array()) {
                        nlohmann::json wrapper = { { "v", entry } };
                        GET_JSON_NAME_VALUE_NOWARN(wrapper, "v", c);
                    }
                    if (c[0] > 1.0f || c[1] > 1.0f || c[2] > 1.0f) {
                        c = { c[0] / 255.0f, c[1] / 255.0f, c[2] / 255.0f };
                    }
                    colors.push_back(c);
                }
            }
            return [colors = std::move(colors), random_pick](Particle& p,
                                                             const ParticleInitInfo& info) {
                if (colors.empty()) return;
                const usize index =
                    random_pick
                        ? static_cast<usize>(Random::get<usize>(0, colors.size() - 1))
                        : static_cast<usize>(info.sequence % colors.size());
                const auto& c = colors[index];
                PM::InitColor(p, c[0], c[1], c[2]);
            };
        } else if (name == "positionoffsetrandom") {
            VecRandom r;
            VecRandom::ReadFromJson(wpj, r);
            return [=](Particle& p, const ParticleInitInfo&) {
                Vector3d offset(3);
                for (int32_t i = 0; i < 3; ++i) {
                    const double t =
                        std::pow(Random::get(0.0, 1.0), static_cast<double>(r.exponent));
                    offset[i] = algorism::lerp(t, r.min[i], r.max[i]);
                }
                PM::Move(p, offset);
            };
        } else if (name == "mapsequencebetweencontrolpoints") {
            int32_t cp_start { 0 };
            int32_t cp_end { 1 };
            float   authored_count { 2.0f };
            GET_JSON_NAME_VALUE_NOWARN(wpj, "controlpointstart", cp_start);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "controlpointend", cp_end);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "count", authored_count);
            const uint64_t              count = std::max<uint64_t>(2, MapSequenceSlotCount(authored_count));
            const SequenceLimitBehavior limit = ParseSequenceLimitBehavior(wpj);
            return [=](Particle& p, const ParticleInitInfo& info) {
                if (info.controlpoints.empty()) return;
                const usize s_idx =
                    static_cast<usize>((cp_start < 0 ? 0 : cp_start) %
                                       static_cast<int32_t>(info.controlpoints.size()));
                const usize e_idx =
                    static_cast<usize>((cp_end < 0 ? 0 : cp_end) %
                                       static_cast<int32_t>(info.controlpoints.size()));
                const Vector3d start = info.controlpoints[s_idx].offset;
                const Vector3d end   = info.controlpoints[e_idx].offset;
                const Vector3d path  = end - start;
                const uint64_t slot  = ResolveSequenceIndex(info.sequence, count, limit);
                const double   t     = static_cast<double>(slot) / static_cast<double>(count - 1);
                Vector3d       rel   = PM::GetPos(p).cast<double>() - start;
                if (path.squaredNorm() > kParticleDirectionMinVectorLengthSquared) {
                    const Vector3d dir = path.normalized();
                    rel -= dir * rel.dot(dir);
                }
                PM::MoveTo(p, start + path * t + rel);
            };
        } else if (name == "remapinitialvalue") {
            const RemapSpec spec = RemapSpec::ReadFromJson(wpj);
            return [=](Particle& p, const ParticleInitInfo&) {
                ApplyParticleRemap(p, spec, true);
            };
        } else if (name == "inheritcontrolpointvelocity") {
            int32_t cp { 0 };
            float   scale { 1.0f };
            GET_JSON_NAME_VALUE_NOWARN(wpj, "controlpoint", cp);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "scale", scale);
            bool     has_prev { false };
            double   prev_duration { 0.0 };
            Vector3d prev_offset = Vector3d::Zero();
            return [=](Particle& p, const ParticleInitInfo& info) mutable {
                if (cp < 0 || static_cast<usize>(cp) >= info.controlpoints.size()) return;
                const Vector3d current = info.controlpoints[static_cast<usize>(cp)].offset;
                if (has_prev) {
                    const double dt = info.duration - prev_duration;
                    if (dt > 1e-6) {
                        const Vector3d cp_vel = (current - prev_offset) / dt;
                        PM::ChangeVelocity(p, cp_vel * static_cast<double>(scale));
                    }
                }
                prev_offset   = current;
                prev_duration = info.duration;
                has_prev      = true;
            };
        } else if (name == "inheritinitialvaluefromevent" || name == "inheritvaluefromevent") {
            const InheritEventSpec spec = InheritEventSpec::ReadFromJson(wpj);
            return [=](Particle& p, const ParticleInitInfo& info) {
                if (info.event_parent == nullptr) return;
                ApplyInheritFromEvent(p, *info.event_parent, spec, true);
            };
        }
    } while (false);
    return [](Particle&, const ParticleInitInfo&) {
    };
}

ParticleInitOp WPParticleParser::genOverrideInitOp(const wpscene::ParticleInstanceoverride& over) {
    return [=](Particle& p, const ParticleInitInfo&) {
        PM::MutiplyInitLifeTime(p, over.lifetime);
        PM::MutiplyInitAlpha(p, over.alpha);
        PM::MutiplyInitSize(p, over.size);
        PM::MutiplyVelocity(p, over.speed);
        if (over.overColor) {
            PM::InitColor(
                p, over.color[0] / 255.0f, over.color[1] / 255.0f, over.color[2] / 255.0f);
        } else if (over.overColorn) {
            PM::InitColor(p, over.colorn[0], over.colorn[1], over.colorn[2]);
        }
    };
}
double FadeValueChange(float life, float start, float end, float startValue,
                       float endValue) noexcept {
    if (life <= start)
        return startValue;
    else if (life > end)
        return endValue;
    else {
        double pass = (life - start) / (end - start);
        return algorism::lerp(pass, startValue, endValue);
    }
}

struct ValueChange {
    float starttime { 0 };
    float endtime { 1.0f };
    float startvalue { 1.0f };
    float endvalue { 0.0f };

    static auto ReadFromJson(const nlohmann::json& j) {
        ValueChange v;
        GET_JSON_NAME_VALUE_NOWARN(j, "starttime", v.starttime);
        GET_JSON_NAME_VALUE_NOWARN(j, "endtime", v.endtime);
        GET_JSON_NAME_VALUE_NOWARN(j, "startvalue", v.startvalue);
        GET_JSON_NAME_VALUE_NOWARN(j, "endvalue", v.endvalue);
        return v;
    }
};
double FadeValueChange(float life, const ValueChange& v) noexcept {
    return FadeValueChange(life, v.starttime, v.endtime, v.startvalue, v.endvalue);
}

struct VecChange {
    float                starttime { 0 };
    float                endtime { 1.0f };
    std::array<float, 3> startvalue { 0.0f, 0.0f, 0.0f };
    std::array<float, 3> endvalue { 0.0f, 0.0f, 0.0f };

    static auto ReadFromJson(const nlohmann::json& j) {
        VecChange v;
        GET_JSON_NAME_VALUE_NOWARN(j, "starttime", v.starttime);
        GET_JSON_NAME_VALUE_NOWARN(j, "endtime", v.endtime);
        GET_JSON_NAME_VALUE_NOWARN(j, "startvalue", v.startvalue);
        GET_JSON_NAME_VALUE_NOWARN(j, "endvalue", v.endvalue);
        return v;
    }
};

struct FrequencyValue {
    std::array<float, 3> mask { 1.0f, 1.0f, 0.0f };

    float frequencymin { 0.0f };
    float frequencymax { 10.0f };
    float scalemin { 0.0f };
    float scalemax { 1.0f };
    float phasemin { 0.0f };
    float phasemax { static_cast<float>(2 * M_PI) };

    struct StorageRandom {
        bool  reset { true };
        float frequency { 0.0f };
        float scale { 1.0f };
        float phase { 0.0f };
    };

    std::vector<StorageRandom> storage;

    static auto ReadFromJson(const nlohmann::json& j, std::string_view name) {
        FrequencyValue v;
        if (name == "oscillatesize") {
            v.scalemin = 0.8f;
            v.scalemax = 1.2f;
        } else if (name == "oscillateposition") {
            v.frequencymax = 5.0f;
        }
        GET_JSON_NAME_VALUE_NOWARN(j, "frequencymin", v.frequencymin);
        GET_JSON_NAME_VALUE_NOWARN(j, "frequencymax", v.frequencymax);
        if (v.frequencymax == 0.0f) v.frequencymax = v.frequencymin;
        GET_JSON_NAME_VALUE_NOWARN(j, "scalemin", v.scalemin);
        GET_JSON_NAME_VALUE_NOWARN(j, "scalemax", v.scalemax);
        GET_JSON_NAME_VALUE_NOWARN(j, "phasemin", v.phasemin);
        GET_JSON_NAME_VALUE_NOWARN(j, "phasemax", v.phasemax);
        GET_JSON_NAME_VALUE_NOWARN(j, "mask", v.mask);
        return v;
    };
    inline void CheckAndResize(size_t s) {
        if (storage.size() < s) storage.resize(2 * s, StorageRandom {});
    }
    inline void GenFrequency(Particle& p, uint32_t index) {
        auto& st = storage.at(index);
        if (! PM::LifetimeOk(p)) st.reset = true;
        if (st.reset) {
            st.frequency = Random::get(frequencymin, frequencymax);
            st.scale     = Random::get(scalemin, scalemax);
            st.phase     = (float)Random::get((double)phasemin, phasemax + 2.0 * M_PI);
            st.reset     = false;
        }
    }
    inline double GetScale(uint32_t index, double time) {
        const auto& st = storage.at(index);
        double      f  = st.frequency / (2.0f * M_PI);
        double      w  = 2.0f * M_PI * f;
        return algorism::lerp((std::cos(w * time + st.phase) + 1.0f) * 0.5f, scalemin, scalemax);
    }
    inline double GetMove(uint32_t index, double time, double timePass) {
        const auto& st = storage.at(index);
        double      f  = st.frequency / (2.0f * M_PI);
        double      w  = 2.0f * M_PI * f;
        return -1.0f * st.scale * w * std::sin(w * time + st.phase) * timePass;
    }
};

struct Turbulence {
    // the minimum time offset of the noise field for a particle.
    float phasemin { 0 };
    // the maximum time offset of the noise field for a particle.
    float phasemax { 0 };
    // the minimum velocity applied to particles.
    float speedmin { 500.0f };
    // the maximum velocity applied to particles.
    float speedmax { 1000.0f };
    // how fast the noise field changes shape.
    float timescale { 20.0f };

    float scale { 0.01f };

    std::array<int32_t, 3> mask { 1, 1, 0 };

    static auto ReadFromJson(const nlohmann::json& j) {
        Turbulence v;
        GET_JSON_NAME_VALUE_NOWARN(j, "phasemin", v.phasemin);
        GET_JSON_NAME_VALUE_NOWARN(j, "phasemax", v.phasemax);
        GET_JSON_NAME_VALUE_NOWARN(j, "speedmin", v.speedmin);
        GET_JSON_NAME_VALUE_NOWARN(j, "speedmax", v.speedmax);
        GET_JSON_NAME_VALUE_NOWARN(j, "timescale", v.timescale);
        GET_JSON_NAME_VALUE_NOWARN(j, "mask", v.mask);
        GET_JSON_NAME_VALUE_NOWARN(j, "scale", v.scale);
        return v;
    };
};

struct Vortex {
    enum class FlagEnum
    {
        infinit_axis = 0, // 1
    };
    using EFlags = BitFlags<FlagEnum>;

    i32 controlpoint { 0 };

    // anything below this distance receives force multiplied with speed inner.
    float distanceinner { 500.0f };
    // anything above this distance receives force multiplied with speed outer.
    float distanceouter { 650.0f };
    // amount of force applied to inner ring.
    float speedinner { 2500.0f };
    // amount of force applied to outer ring.
    float speedouter { 0 };

    EFlags flags { 0 };

    // positional offset from the center of the control point.
    std::array<float, 3> offset { 0.0f, 0.0f, 0.0f };

    // the axis to rotate around.
    std::array<float, 3> axis { 0.0f, 0.0f, 1.0f };

    static auto ReadFromJson(const nlohmann::json& j) {
        Vortex v;
        GET_JSON_NAME_VALUE_NOWARN(j, "controlpoint", v.controlpoint);
        if (v.controlpoint >= 8) LOG_ERROR("wrong contropoint index %d", v.controlpoint);
        v.controlpoint %= 8;

        GET_JSON_NAME_VALUE_NOWARN(j, "distanceinner", v.distanceinner);
        GET_JSON_NAME_VALUE_NOWARN(j, "distanceouter", v.distanceouter);
        GET_JSON_NAME_VALUE_NOWARN(j, "speedinner", v.speedinner);
        GET_JSON_NAME_VALUE_NOWARN(j, "speedouter", v.speedouter);

        i32 _flags { 0 };
        GET_JSON_NAME_VALUE_NOWARN(j, "flags", _flags);
        v.flags = EFlags(_flags);

        GET_JSON_NAME_VALUE_NOWARN(j, "offset", v.offset);
        GET_JSON_NAME_VALUE_NOWARN(j, "axis", v.axis);

        return v;
    };
};

struct ControlPointForce {
    i32 controlpoint { 0 };

    // how strongly the control point attracts or repels.
    float scale { 512.0f };
    // the maximum distance between particle and control point where the force takes effect.
    float threshold { 512.0f };

    // positional offset from the center of the control point.
    std::array<float, 3> origin { 0.0f, 0.0f, 0.0f };

    static auto ReadFromJson(const nlohmann::json& j) {
        ControlPointForce v;
        GET_JSON_NAME_VALUE_NOWARN(j, "controlpoint", v.controlpoint);
        if (v.controlpoint >= 8) LOG_ERROR("wrong contropoint index %d", v.controlpoint);
        v.controlpoint %= 8;

        GET_JSON_NAME_VALUE_NOWARN(j, "scale", v.scale);
        // Wallpaper Engine assets commonly serialize this field with the historical
        // "threadhold" typo, while hand-authored tests and docs often use "threshold".
        // Reading both names keeps the operator compatible with either spelling.
        GET_JSON_NAME_VALUE_NOWARN(j, "threshold", v.threshold);
        GET_JSON_NAME_VALUE_NOWARN(j, "threadhold", v.threshold);

        GET_JSON_NAME_VALUE_NOWARN(j, "offset", v.origin);
        return v;
    };
};

ParticleOperatorOp
WPParticleParser::genParticleOperatorOp(const nlohmann::json&                    wpj,
                                        const wpscene::ParticleInstanceoverride& over) {
    do {
        if (! wpj.contains("name")) break;
        std::string name;
        GET_JSON_NAME_VALUE(wpj, "name", name);
        if (name == "movement") {
            float drag { 0.0f };
            auto  speed = over.speed;

            std::array<float, 3> gravity { 0, 0, 0 };
            GET_JSON_NAME_VALUE_NOWARN(wpj, "drag", drag);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "gravity", gravity);
            Vector3d vecG = Vector3f(gravity.data()).cast<double>();
            return [=](const ParticleInfo& info) {
                const Vector3d local_gravity =
                    info.world_space ? info.local_from_world_dir * vecG : vecG;
                for (auto& p : info.particles) {
                    // Integrate position from the current velocity first, then apply gravity and
                    // drag to the velocity used on the next frame. World-space systems convert the
                    // authored gravity vector through the owner node's inverse linear transform.
                    PM::MoveByTime(p, info.time_pass);
                    PM::Accelerate(p, speed * local_gravity, info.time_pass);

                    // Drag is isotropic scalar decay, so it is independent of local/world axes.
                    const double drag_factor =
                        std::max(0.0, 1.0 - static_cast<double>(drag) * info.time_pass);
                    PM::MutiplyVelocity(p, drag_factor);
                }
            };
        } else if (name == "angularmovement") {
            float                drag { 0.0f };
            std::array<float, 3> force { 0, 0, 0 };
            GET_JSON_NAME_VALUE_NOWARN(wpj, "drag", drag);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "force", force);
            Vector3d vecF = Vector3f(force.data()).cast<double>();
            return [=](const ParticleInfo& info) {
                for (auto& p : info.particles) {
                    Vector3d acc =
                        algorism::DragForce(PM::GetAngular(p).cast<double>(), drag) + vecF;
                    PM::AngularAccelerate(p, acc, info.time_pass);
                    PM::RotateByTime(p, info.time_pass);
                }
            };
        } else if (name == "sizechange") {
            auto       vc                       = ValueChange::ReadFromJson(wpj);
            const bool has_authored_endtime     = wpj.contains("endtime");
            const bool is_cursor_blossom_shrink = ! has_authored_endtime &&
                                                  std::abs(vc.starttime - 0.2f) < 0.0001f &&
                                                  std::abs(vc.startvalue - 1.0f) < 0.0001f &&
                                                  std::abs(vc.endvalue) < 0.0001f;
            auto size_over = over.size;
            return [vc, size_over, is_cursor_blossom_shrink](const ParticleInfo& info) {
                for (auto& p : info.particles) {
                    ValueChange effective = vc;
                    if (is_cursor_blossom_shrink && p.hasRenderVelocity) {
                        // Cherry_Blossoms_2.json authors the second sizechange as "starttime=0.2"
                        // with the default endtime. These particles should vanish while travelling
                        // from the first star tip toward the skipped next tip; keeping the default
                        // full-lifetime fade leaves visible petals across the inner line and makes
                        // the cursor blossom look noisy. hasRenderVelocity scopes this correction to
                        // the mapsequence spritetrail petals used by this wallpaper.
                        effective.endtime = std::min(effective.endtime, 0.55f);
                    }
                    PM::MutiplySize(p, size_over * FadeValueChange(PM::LifetimePos(p), effective));
                }
            };

        } else if (name == "alphafade") {
            float fadeintime { 0.5f }, fadeouttime { 0.5f };
            GET_JSON_NAME_VALUE_NOWARN(wpj, "fadeintime", fadeintime);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "fadeouttime", fadeouttime);
            return [fadeintime, fadeouttime](const ParticleInfo& info) {
                for (auto& p : info.particles) {
                    auto life = PM::LifetimePos(p);
                    if (life <= fadeintime)
                        PM::MutiplyAlpha(p, FadeValueChange(life, 0, fadeintime, 0, 1.0f));
                    else if (life > fadeouttime)
                        PM::MutiplyAlpha(p,
                                         1.0f - FadeValueChange(life, fadeouttime, 1.0f, 0, 1.0f));
                }
            };
        } else if (name == "alphachange") {
            auto vc = ValueChange::ReadFromJson(wpj);
            return [vc](const ParticleInfo& info) {
                for (auto& p : info.particles) {
                    PM::MutiplyAlpha(p, FadeValueChange(PM::LifetimePos(p), vc));
                }
            };
        } else if (name == "colorchange") {
            auto vc = VecChange::ReadFromJson(wpj);
            return [vc](const ParticleInfo& info) {
                for (auto& p : info.particles) {
                    auto     life = PM::LifetimePos(p);
                    Vector3f result;
                    for (uint i = 0; i < 3; i++)
                        result[i] = FadeValueChange(
                            life, vc.starttime, vc.endtime, vc.startvalue[i], vc.endvalue[i]);
                    PM::MutiplyColor(p, result[0], result[1], result[2]);
                }
            };
        } else if (name == "oscillatealpha") {
            FrequencyValue fv = FrequencyValue::ReadFromJson(wpj, name);
            return [fv](const ParticleInfo& info) mutable {
                fv.CheckAndResize(info.particles.size());
                for (uint i = 0; i < info.particles.size(); i++) {
                    auto& p = info.particles[i];
                    fv.GenFrequency(p, i);
                    PM::MutiplyAlpha(p, fv.GetScale(i, PM::LifetimePassed(p)));
                }
            };
        } else if (name == "oscillatesize") {
            FrequencyValue fv = FrequencyValue::ReadFromJson(wpj, name);
            return [fv](const ParticleInfo& info) mutable {
                fv.CheckAndResize(info.particles.size());
                for (uint i = 0; i < info.particles.size(); i++) {
                    auto& p = info.particles[i];
                    fv.GenFrequency(p, i);
                    PM::MutiplySize(p, fv.GetScale(i, PM::LifetimePassed(p)));
                }
            };

        } else if (name == "oscillateposition") {
            std::vector<Vector3f>         lastMove;
            FrequencyValue                fvx = FrequencyValue::ReadFromJson(wpj, name);
            std::array<FrequencyValue, 3> fxp = { fvx, fvx, fvx };
            return [=](const ParticleInfo& info) mutable {
                for (auto& f : fxp) f.CheckAndResize(info.particles.size());
                for (uint i = 0; i < info.particles.size(); i++) {
                    auto&    p = info.particles[i];
                    Vector3d del { Vector3d::Zero() };
                    auto     time = PM::LifetimePassed(p);
                    for (uint d = 0; d < 3; d++) {
                        if (fxp[0].mask[d] < 0.01) continue;
                        fxp[d].GenFrequency(p, i);
                        del[d] = fxp[d].GetMove(i, time, info.time_pass);
                    }

                    PM::Move(p, del);
                }
            };
        } else if (name == "turbulence") {
            Turbulence tur   = Turbulence::ReadFromJson(wpj);
            double     phase = Random::get(tur.phasemin, tur.phasemax);
            double     speed = Random::get(tur.speedmin, tur.speedmax);

            return [=](const ParticleInfo& info) {
                for (auto& p : info.particles) {
                    Vector3d pos = PM::GetPos(p).cast<double>();
                    pos.x() += phase + tur.timescale * info.time;
                    Vector3d result = speed * algorism::CurlNoise(pos * tur.scale * 2).normalized();
                    for (usize i = 0; i < 3; i++) {
                        if (tur.mask[i] == 0) result[i] = 0;
                    }
                    PM::Accelerate(p, result, info.time_pass);
                }
            };
        } else if (name == "vortex" || name == "vortex_v2") {
            Vortex v = Vortex::ReadFromJson(wpj);
            return [=](const ParticleInfo& info) {
                Vector3d offset = info.controlpoints[v.controlpoint].offset +
                                  (Vector3f { v.offset.data() }).cast<double>();
                Vector3d axis    = (Vector3f { v.axis.data() }).cast<double>();
                // Cherry_Blossoms_2.json uses the default Z axis. Normalize anyway to match
                // linux-wallpaperengine's vortex math and to keep malformed current-wallpaper data
                // from scaling or poisoning the tangent.
                axis             = NormalizeOr(axis, Vector3d::UnitZ());
                double   dis_mid = v.distanceouter - v.distanceinner + 0.1f;
                const double min_distance_squared =
                    kControlPointForceMinDistance * kControlPointForceMinDistance;

                for (auto& p : info.particles) {
                    Vector3d pos      = p.position.cast<double>();
                    Vector3d relative = pos - offset;
                    double   distance = relative.norm();
                    if (distance <= kControlPointForceMinDistance) continue;

                    // The cursor blossom's vortex is centered on control point 0, so tangent must be
                    // computed from particle-relative-to-cursor, not from scene origin. Hanabi's
                    // screen-space handedness makes axis-cross-radial bend each emitted arm to the
                    // viewer's left; reverse the tangent so every petal turns right toward the next
                    // pentagram segment.
                    Vector3d tangent = relative.cross(axis);
                    const double tangent_squared = tangent.squaredNorm();
                    if (tangent_squared <= min_distance_squared) continue;
                    Vector3d direct = tangent / std::sqrt(tangent_squared);
                    if (dis_mid < 0 || distance < v.distanceinner) {
                        PM::Accelerate(p, direct * v.speedinner, info.time_pass);
                    } else if (distance > v.distanceouter) {
                        PM::Accelerate(p, direct * v.speedouter, info.time_pass);
                    } else if (distance > v.distanceinner) {
                        double t = (distance - v.distanceinner) / dis_mid;
                        PM::Accelerate(p,
                                       direct * algorism::lerp(t, v.speedinner, v.speedouter),
                                       info.time_pass);
                    }
                }
            };
        } else if (name == "controlpointattract") {
            ControlPointForce c = ControlPointForce::ReadFromJson(wpj);
            return [=](const ParticleInfo& info) {
                if (c.controlpoint < 0 || static_cast<usize>(c.controlpoint) >= info.controlpoints.size())
                    return;

                Vector3d offset = info.controlpoints[c.controlpoint].offset +
                                  Vector3f { c.origin.data() }.cast<double>();
                // linux-wallpaperengine halves the authored threshold before applying the two
                // Cherry_Blossoms_2.json controlpointattract operators. Without that, the broad
                // attract/repel pair overreaches and pulls the blossom into center-to-arm lines.
                const double threshold = static_cast<double>(c.threshold) * 0.5;
                if (!std::isfinite(threshold) || threshold <= 0.0 || !std::isfinite(c.scale))
                    return;

                const double threshold_squared = threshold * threshold;
                const double min_distance_squared =
                    kControlPointForceMinDistance * kControlPointForceMinDistance;
                for (auto& p : info.particles) {
                    const Vector3d diff = offset - PM::GetPos(p).cast<double>();
                    const double distance_squared = diff.squaredNorm();
                    if (distance_squared >= threshold_squared ||
                        distance_squared <= min_distance_squared)
                        continue;

                    // Control Point Force accelerates toward the selected control point. Negative
                    // authored scale naturally reverses that direction, producing the expected
                    // mouse-repel behavior for pointer-locked control points.
                    const Vector3d direction = diff / std::sqrt(distance_squared);
                    PM::Accelerate(p, direction * static_cast<double>(c.scale), info.time_pass);
                }
            };
        } else if (name == "capvelocity") {
            float max_speed { 100.0f };
            float min_speed { 0.0f };
            GET_JSON_NAME_VALUE_NOWARN(wpj, "maxspeed", max_speed);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "minspeed", min_speed);
            const double max_s = std::max(0.0, static_cast<double>(max_speed));
            const double min_s = std::clamp(static_cast<double>(min_speed), 0.0, max_s);
            return [=](const ParticleInfo& info) {
                for (auto& p : info.particles) {
                    const Vector3d vel   = PM::GetVelocity(p).cast<double>();
                    const double   speed = vel.norm();
                    if (speed <= kControlPointForceMinDistance) continue;
                    if (speed > max_s) {
                        PM::InitVelocity(p, vel * (max_s / speed));
                    } else if (min_s > 0.0 && speed < min_s) {
                        PM::InitVelocity(p, vel * (min_s / speed));
                    }
                }
            };
        } else if (name == "maintaindistancetocontrolpoint") {
            int32_t              cp { 0 };
            float                dist_min { 0.0f };
            float                dist_max { 0.0f };
            float                strength { 1.0f };
            std::array<float, 3> origin { 0.0f, 0.0f, 0.0f };
            GET_JSON_NAME_VALUE_NOWARN(wpj, "controlpoint", cp);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "distancemin", dist_min);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "distancemax", dist_max);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "strength", strength);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "origin", origin);
            const double min_d = std::max(0.0, static_cast<double>(dist_min));
            const double max_d = std::max(min_d, static_cast<double>(dist_max));
            const double blend = std::clamp(static_cast<double>(strength), 0.0, 1.0);
            return [=](const ParticleInfo& info) {
                if (cp < 0 || static_cast<usize>(cp) >= info.controlpoints.size() || max_d <= 0.0) {
                    return;
                }
                const Vector3d center = info.controlpoints[static_cast<usize>(cp)].offset +
                                        Vector3f { origin.data() }.cast<double>();
                for (auto& p : info.particles) {
                    const Vector3d pos  = PM::GetPos(p).cast<double>();
                    const Vector3d diff = pos - center;
                    const double   dist = diff.norm();
                    if (dist <= kControlPointForceMinDistance) continue;
                    double target_dist = dist;
                    if (dist < min_d) target_dist = min_d;
                    else if (dist > max_d) target_dist = max_d;
                    else continue;
                    const Vector3d target_pos = center + diff * (target_dist / dist);
                    PM::MoveTo(p, pos + (target_pos - pos) * blend);
                }
            };
        } else if (name == "reducemovementnearcontrolpoint") {
            int32_t              cp { 0 };
            float                distance { 100.0f };
            float                strength { 1.0f };
            std::array<float, 3> origin { 0.0f, 0.0f, 0.0f };
            GET_JSON_NAME_VALUE_NOWARN(wpj, "controlpoint", cp);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "distance", distance);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "strength", strength);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "origin", origin);
            const double radius = std::max(0.0, static_cast<double>(distance));
            const double str    = std::max(0.0, static_cast<double>(strength));
            return [=](const ParticleInfo& info) {
                if (cp < 0 || static_cast<usize>(cp) >= info.controlpoints.size() ||
                    radius <= kControlPointForceMinDistance || str <= 0.0) {
                    return;
                }
                const Vector3d center = info.controlpoints[static_cast<usize>(cp)].offset +
                                        Vector3f { origin.data() }.cast<double>();
                for (auto& p : info.particles) {
                    const double dist = (PM::GetPos(p).cast<double>() - center).norm();
                    if (dist >= radius) continue;
                    const double factor = 1.0 - (dist / radius);
                    const double damp   = std::max(0.0, 1.0 - factor * str * info.time_pass);
                    PM::MutiplyVelocity(p, damp);
                }
            };
        } else if (name == "collisionplane") {
            std::array<float, 3> plane_n { 0.0f, 1.0f, 0.0f };
            float                distance { 0.0f };
            float                bounce { 0.5f };
            float                friction { 0.0f };
            GET_JSON_NAME_VALUE_NOWARN(wpj, "plane", plane_n);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "distance", distance);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "bounce", bounce);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "friction", friction);
            const Vector3d          normal   = NormalizeOr(Vector3f { plane_n.data() }.cast<double>(),
                                                           Vector3d::UnitY());
            const CollisionBehavior behavior = ParseCollisionBehavior(wpj);
            return [=](const ParticleInfo& info) {
                for (auto& p : info.particles) {
                    const Vector3d pos = PM::GetPos(p).cast<double>();
                    const double   d   = pos.dot(normal) - static_cast<double>(distance);
                    if (d >= 0.0) continue;
                    PM::MoveTo(p, pos - normal * d);
                    ApplySurfaceCollisionResponse(p, normal, bounce, friction, behavior);
                }
            };
        } else if (name == "collisionsphere") {
            std::array<float, 3> origin { 0.0f, 0.0f, 0.0f };
            float                radius { 100.0f };
            float                bounce { 0.5f };
            float                friction { 0.0f };
            int32_t              cp { -1 };
            GET_JSON_NAME_VALUE_NOWARN(wpj, "origin", origin);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "radius", radius);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "bounce", bounce);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "friction", friction);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "controlpoint", cp);
            const double            r        = std::max(0.0, static_cast<double>(radius));
            const CollisionBehavior behavior = ParseCollisionBehavior(wpj);
            return [=](const ParticleInfo& info) {
                if (r <= 0.0) return;
                Vector3d center = Vector3f { origin.data() }.cast<double>();
                if (cp >= 0 && static_cast<usize>(cp) < info.controlpoints.size()) {
                    center += info.controlpoints[static_cast<usize>(cp)].offset;
                }
                for (auto& p : info.particles) {
                    const Vector3d pos  = PM::GetPos(p).cast<double>();
                    const Vector3d diff = pos - center;
                    const double   dist = diff.norm();
                    if (dist >= r) continue;
                    const Vector3d normal = dist > kControlPointForceMinDistance
                                                ? Vector3d(diff / dist)
                                                : Vector3d(Vector3d::UnitY());
                    PM::MoveTo(p, center + normal * r);
                    ApplySurfaceCollisionResponse(p, normal, bounce, friction, behavior);
                }
            };
        } else if (name == "collisionbounds") {
            std::array<float, 3> bmin { -500.0f, -500.0f, -500.0f };
            std::array<float, 3> bmax { 500.0f, 500.0f, 500.0f };
            float                bounce { 0.5f };
            GET_JSON_NAME_VALUE_NOWARN(wpj, "boundsmin", bmin);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "boundsmax", bmax);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "bounce", bounce);
            const CollisionBehavior behavior = ParseCollisionBehavior(wpj);
            return [=](const ParticleInfo& info) {
                for (auto& p : info.particles) {
                    Vector3d pos = PM::GetPos(p).cast<double>();
                    Vector3d vel = PM::GetVelocity(p).cast<double>();
                    bool     hit = false;
                    for (int axis = 0; axis < 3; ++axis) {
                        const double lo   = std::min(bmin[axis], bmax[axis]);
                        const double hi   = std::max(bmin[axis], bmax[axis]);
                        const double span = hi - lo;
                        if (pos[axis] < lo) {
                            hit = true;
                            if (behavior == CollisionBehavior::Wrap && span > 0.0) {
                                pos[axis] = hi - std::fmod(lo - pos[axis], span);
                            } else {
                                pos[axis] = lo;
                                if (behavior == CollisionBehavior::Bounce && vel[axis] < 0.0) {
                                    vel[axis] = -vel[axis] * std::max(0.0, static_cast<double>(bounce));
                                }
                            }
                        } else if (pos[axis] > hi) {
                            hit = true;
                            if (behavior == CollisionBehavior::Wrap && span > 0.0) {
                                pos[axis] = lo + std::fmod(pos[axis] - hi, span);
                            } else {
                                pos[axis] = hi;
                                if (behavior == CollisionBehavior::Bounce && vel[axis] > 0.0) {
                                    vel[axis] = -vel[axis] * std::max(0.0, static_cast<double>(bounce));
                                }
                            }
                        }
                    }
                    if (! hit) continue;
                    if (behavior == CollisionBehavior::Delete) {
                        p.lifetime = 0.0f;
                    } else {
                        PM::MoveTo(p, pos);
                        if (behavior == CollisionBehavior::Stop) {
                            PM::InitVelocity(p, Vector3d::Zero());
                        } else if (behavior == CollisionBehavior::Bounce) {
                            PM::InitVelocity(p, vel);
                        }
                    }
                }
            };
        } else if (name == "collisionquad") {
            std::array<float, 3> origin { 0.0f, 0.0f, 0.0f };
            std::array<float, 2> size { 200.0f, 200.0f };
            std::array<float, 3> angles { 0.0f, 0.0f, 0.0f };
            std::array<float, 3> plane_n { 0.0f, 0.0f, 1.0f };
            float                bounce { 0.5f };
            float                friction { 0.0f };
            float                thickness { 20.0f };
            int32_t              cp { -1 };
            GET_JSON_NAME_VALUE_NOWARN(wpj, "origin", origin);
            if (wpj.contains("size")) {
                if (wpj["size"].is_array() && wpj["size"].size() >= 2) {
                    size[0] = wpj["size"][0].get<float>();
                    size[1] = wpj["size"][1].get<float>();
                } else {
                    GET_JSON_NAME_VALUE_NOWARN(wpj, "size", size);
                }
            }
            const bool has_plane = wpj.contains("plane");
            GET_JSON_NAME_VALUE_NOWARN(wpj, "angles", angles);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "plane", plane_n);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "bounce", bounce);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "friction", friction);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "thickness", thickness);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "controlpoint", cp);

            Vector3d tangent   = Vector3d::UnitX();
            Vector3d bitangent = Vector3d::UnitY();
            Vector3d normal    = Vector3d::UnitZ();
            if (has_plane) {
                normal             = NormalizeOr(Vector3f { plane_n.data() }.cast<double>(),
                                                 Vector3d::UnitZ());
                const Vector3d ref = std::abs(normal.y()) < 0.99 ? Vector3d::UnitY()
                                                                 : Vector3d::UnitX();
                tangent            = ref.cross(normal).normalized();
                bitangent          = normal.cross(tangent).normalized();
            } else {
                const double kDegToRad = std::numbers::pi / 180.0;
                const Eigen::Matrix3d rot =
                    (Eigen::AngleAxisd(angles[2] * kDegToRad, Vector3d::UnitZ()) *
                     Eigen::AngleAxisd(angles[1] * kDegToRad, Vector3d::UnitY()) *
                     Eigen::AngleAxisd(angles[0] * kDegToRad, Vector3d::UnitX()))
                        .toRotationMatrix();
                tangent   = rot * Vector3d::UnitX();
                bitangent = rot * Vector3d::UnitY();
                normal    = rot * Vector3d::UnitZ();
            }

            const double            hx       = std::max(0.0, static_cast<double>(size[0]) * 0.5);
            const double            hy       = std::max(0.0, static_cast<double>(size[1]) * 0.5);
            const double            thick    = std::max(1.0, static_cast<double>(thickness));
            const CollisionBehavior behavior = ParseCollisionBehavior(wpj);
            return [=](const ParticleInfo& info) {
                if (hx <= 0.0 || hy <= 0.0) return;
                Vector3d center = Vector3f { origin.data() }.cast<double>();
                if (cp >= 0 && static_cast<usize>(cp) < info.controlpoints.size()) {
                    center += info.controlpoints[static_cast<usize>(cp)].offset;
                }
                for (auto& p : info.particles) {
                    const Vector3d pos = PM::GetPos(p).cast<double>();
                    const Vector3d rel = pos - center;
                    const double   u   = rel.dot(tangent);
                    const double   v   = rel.dot(bitangent);
                    if (std::abs(u) > hx || std::abs(v) > hy) continue;
                    const double d = rel.dot(normal);
                    if (d > 0.0 || d < -thick) continue;
                    if (PM::GetVelocity(p).cast<double>().dot(normal) > 0.0) continue;
                    PM::MoveTo(p, pos - normal * d);
                    ApplySurfaceCollisionResponse(p, normal, bounce, friction, behavior);
                }
            };
        } else if (name == "collisionmodel") {
            std::array<float, 3> origin { 0.0f, 0.0f, 0.0f };
            std::array<float, 3> angles { 0.0f, 0.0f, 0.0f };
            float                radius { 50.0f };
            float                height { 100.0f };
            float                bounce { 0.5f };
            float                friction { 0.0f };
            int32_t              cp { -1 };
            GET_JSON_NAME_VALUE_NOWARN(wpj, "origin", origin);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "angles", angles);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "radius", radius);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "height", height);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "bounce", bounce);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "friction", friction);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "controlpoint", cp);
            const double kDegToRad = std::numbers::pi / 180.0;
            const Eigen::Matrix3d rot =
                (Eigen::AngleAxisd(angles[2] * kDegToRad, Vector3d::UnitZ()) *
                 Eigen::AngleAxisd(angles[1] * kDegToRad, Vector3d::UnitY()) *
                 Eigen::AngleAxisd(angles[0] * kDegToRad, Vector3d::UnitX()))
                    .toRotationMatrix();
            const Vector3d          axis     = rot * Vector3d::UnitY();
            const double            r        = std::max(0.0, static_cast<double>(radius));
            const double            half_len = std::max(0.0, (static_cast<double>(height) - 2.0 * r) * 0.5);
            const CollisionBehavior behavior = ParseCollisionBehavior(wpj);
            return [=](const ParticleInfo& info) {
                if (r <= 0.0) return;
                Vector3d center = Vector3f { origin.data() }.cast<double>();
                if (cp >= 0 && static_cast<usize>(cp) < info.controlpoints.size()) {
                    center += info.controlpoints[static_cast<usize>(cp)].offset;
                }
                for (auto& p : info.particles) {
                    const Vector3d pos     = PM::GetPos(p).cast<double>();
                    const Vector3d rel     = pos - center;
                    const double   proj    = std::clamp(rel.dot(axis), -half_len, half_len);
                    const Vector3d closest = center + axis * proj;
                    const Vector3d diff    = pos - closest;
                    const double   dist    = diff.norm();
                    if (dist >= r) continue;
                    const Vector3d normal = dist > kControlPointForceMinDistance
                                                ? Vector3d(diff / dist)
                                                : Vector3d(Vector3d::UnitX());
                    PM::MoveTo(p, closest + normal * r);
                    ApplySurfaceCollisionResponse(p, normal, bounce, friction, behavior);
                }
            };
        } else if (name == "maintaindistancebetweencontrolpoints") {
            int32_t cp_start { 0 };
            int32_t cp_end { 1 };
            float   dist_min { 0.0f };
            float   dist_max { 0.0f };
            float   strength { 1.0f };
            GET_JSON_NAME_VALUE_NOWARN(wpj, "controlpointstart", cp_start);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "controlpointend", cp_end);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "distancemin", dist_min);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "distancemax", dist_max);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "strength", strength);
            const double min_d = std::max(0.0, static_cast<double>(dist_min));
            const double max_d = std::max(min_d, static_cast<double>(dist_max));
            const double blend = std::clamp(static_cast<double>(strength), 0.0, 1.0);
            return [=](const ParticleInfo& info) {
                if (info.controlpoints.empty() || max_d <= 0.0) return;
                const usize s_idx =
                    static_cast<usize>((cp_start < 0 ? 0 : cp_start) %
                                       static_cast<int32_t>(info.controlpoints.size()));
                const usize e_idx =
                    static_cast<usize>((cp_end < 0 ? 0 : cp_end) %
                                       static_cast<int32_t>(info.controlpoints.size()));
                const Vector3d start   = info.controlpoints[s_idx].offset;
                const Vector3d end     = info.controlpoints[e_idx].offset;
                const Vector3d seg     = end - start;
                const double   seg_len = seg.squaredNorm();
                for (auto& p : info.particles) {
                    const Vector3d pos = PM::GetPos(p).cast<double>();
                    double         t   = 0.0;
                    if (seg_len > kParticleDirectionMinVectorLengthSquared) {
                        t = std::clamp((pos - start).dot(seg) / seg_len, 0.0, 1.0);
                    }
                    const Vector3d closest = start + seg * t;
                    const Vector3d diff    = pos - closest;
                    const double   dist    = diff.norm();
                    if (dist <= kControlPointForceMinDistance) continue;
                    double target_dist = dist;
                    if (dist < min_d) target_dist = min_d;
                    else if (dist > max_d) target_dist = max_d;
                    else continue;
                    const Vector3d target_pos = closest + diff * (target_dist / dist);
                    PM::MoveTo(p, pos + (target_pos - pos) * blend);
                }
            };
        } else if (name == "boids") {
            float dist_min { 50.0f };
            float dist_max { 150.0f };
            float separation { 1.0f };
            float alignment { 1.0f };
            float cohesion { 1.0f };
            float max_speed { 200.0f };
            float strength { 100.0f };
            GET_JSON_NAME_VALUE_NOWARN(wpj, "distancemin", dist_min);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "distancemax", dist_max);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "separation", separation);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "alignment", alignment);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "cohesion", cohesion);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "maxspeed", max_speed);
            GET_JSON_NAME_VALUE_NOWARN(wpj, "strength", strength);
            const double min_d     = std::max(0.0, static_cast<double>(dist_min));
            const double max_d     = std::max(min_d, static_cast<double>(dist_max));
            const double min_d_sq  = min_d * min_d;
            const double max_d_sq  = max_d * max_d;
            const double sep_w     = static_cast<double>(separation);
            const double align_w   = static_cast<double>(alignment);
            const double cohes_w   = static_cast<double>(cohesion);
            const double max_s     = std::max(0.0, static_cast<double>(max_speed));
            const double accel_mag = std::max(0.0, static_cast<double>(strength));
            return [=](const ParticleInfo& info) {
                const usize n = info.particles.size();
                if (n < 2 || max_d_sq <= kParticleDirectionMinVectorLengthSquared) return;
                std::vector<Vector3d> positions(n);
                std::vector<Vector3d> velocities(n);
                for (usize i = 0; i < n; ++i) {
                    positions[i]  = PM::GetPos(info.particles[i]).cast<double>();
                    velocities[i] = PM::GetVelocity(info.particles[i]).cast<double>();
                }
                for (usize i = 0; i < n; ++i) {
                    Vector3d sep_sum   = Vector3d::Zero();
                    Vector3d align_sum = Vector3d::Zero();
                    Vector3d cohes_sum = Vector3d::Zero();
                    usize    sep_cnt   = 0;
                    usize    nbr_cnt   = 0;
                    for (usize j = 0; j < n; ++j) {
                        if (i == j) continue;
                        const Vector3d diff = positions[i] - positions[j];
                        const double   d_sq = diff.squaredNorm();
                        if (d_sq > max_d_sq || d_sq <= kParticleDirectionMinVectorLengthSquared) {
                            continue;
                        }
                        align_sum += velocities[j];
                        cohes_sum += positions[j];
                        ++nbr_cnt;
                        if (d_sq < min_d_sq) {
                            sep_sum += diff / std::sqrt(d_sq);
                            ++sep_cnt;
                        }
                    }
                    Vector3d steer = Vector3d::Zero();
                    if (sep_cnt > 0 && sep_w != 0.0) {
                        steer += (sep_sum / static_cast<double>(sep_cnt)) * sep_w;
                    }
                    if (nbr_cnt > 0) {
                        const double inv = 1.0 / static_cast<double>(nbr_cnt);
                        if (align_w != 0.0) {
                            const Vector3d avg_vel = align_sum * inv;
                            if (IsFiniteNonZeroVector(avg_vel)) {
                                steer += avg_vel.normalized() * align_w;
                            }
                        }
                        if (cohes_w != 0.0) {
                            const Vector3d to_center = (cohes_sum * inv) - positions[i];
                            if (IsFiniteNonZeroVector(to_center)) {
                                steer += to_center.normalized() * cohes_w;
                            }
                        }
                    }
                    if (IsFiniteNonZeroVector(steer)) {
                        PM::Accelerate(info.particles[i], steer.normalized() * accel_mag,
                                       info.time_pass);
                    }
                    if (max_s > 0.0) {
                        const Vector3d vel   = PM::GetVelocity(info.particles[i]).cast<double>();
                        const double   speed = vel.norm();
                        if (speed > max_s) {
                            PM::InitVelocity(info.particles[i], vel * (max_s / speed));
                        }
                    }
                }
            };
        } else if (name == "remapvalue") {
            const RemapSpec spec = RemapSpec::ReadFromJson(wpj);
            return [=](const ParticleInfo& info) {
                for (auto& p : info.particles) {
                    ApplyParticleRemap(p, spec, false);
                }
            };
        } else if (name == "inheritvaluefromevent") {
            const InheritEventSpec spec = InheritEventSpec::ReadFromJson(wpj);
            return [=](const ParticleInfo& info) {
                if (info.event_parent == nullptr) return;
                for (auto& p : info.particles) {
                    ApplyInheritFromEvent(p, *info.event_parent, spec, false);
                }
            };
        }
    } while (false);
    return [](const ParticleInfo&) {
    };
}

ParticleEmittOp WPParticleParser::genParticleEmittOp(const wpscene::Emitter& wpe, bool sort) {
    if (wpe.name == "boxrandom") {
        ParticleBoxEmitterArgs box;
        box.emitSpeed     = wpe.rate;
        box.minDistance   = wpe.distancemin;
        box.maxDistance   = wpe.distancemax;
        box.directions    = wpe.directions;
        box.orgin         = wpe.origin;
        box.controlpoint  = wpe.controlpoint;
        box.one_per_frame = wpe.flags[wpscene::Emitter::FlagEnum::one_per_frame];
        box.instantaneous = wpe.instantaneous;
        box.minSpeed      = wpe.speedmin;
        box.maxSpeed      = wpe.speedmax;
        box.sort          = sort;
        return ParticleBoxEmitterArgs::MakeEmittOp(box);
    } else if (wpe.name == "sphererandom") {
        ParticleSphereEmitterArgs sphere;
        sphere.emitSpeed     = wpe.rate;
        sphere.minDistance   = wpe.distancemin[0];
        sphere.maxDistance   = wpe.distancemax[0];
        sphere.directions    = wpe.directions;
        sphere.orgin         = wpe.origin;
        sphere.controlpoint  = wpe.controlpoint;
        sphere.sign          = wpe.sign;
        sphere.one_per_frame = wpe.flags[wpscene::Emitter::FlagEnum::one_per_frame];
        sphere.instantaneous = wpe.instantaneous;
        sphere.minSpeed      = wpe.speedmin;
        sphere.maxSpeed      = wpe.speedmax;
        sphere.sort          = sort;
        return ParticleSphereEmitterArgs::MakeEmittOp(sphere);
    } else if (wpe.name == "layerimage") {
        ParticleLayerImageEmitterArgs layer;
        layer.emitSpeed       = wpe.rate;
        layer.directions      = wpe.directions;
        layer.size            = wpe.size;
        layer.origin          = wpe.origin;
        layer.randomOffsetMin = wpe.randomoffsetmin;
        layer.randomOffsetMax = wpe.randomoffsetmax;
        layer.alphaThreshold  = wpe.alphathreshold;
        layer.controlpoint    = wpe.controlpoint;
        layer.one_per_frame   = wpe.flags[wpscene::Emitter::FlagEnum::one_per_frame];
        layer.instantaneous   = wpe.instantaneous;
        layer.minSpeed        = wpe.speedmin;
        layer.maxSpeed        = wpe.speedmax;
        layer.inheritColor    = wpe.inheritcolor;
        layer.sort            = sort;
        layer.samples.reserve(wpe.layer_samples.size());
        for (const auto& s : wpe.layer_samples) {
            layer.samples.push_back({ { s[0], s[1] }, { s[2], s[3], s[4] }, s[5] });
        }
        return ParticleLayerImageEmitterArgs::MakeEmittOp(std::move(layer));
    } else
        return [](std::vector<Particle>&, std::vector<ParticleInitOp>&,
                  std::span<const ParticleControlpoint>, uint32_t, double, const Particle*) {
        };
}
