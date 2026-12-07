#include "backend/scene/internal/parser/WPParticleParser.hpp"
#include "backend/scene/internal/parser/WPSceneParserTestHooks.hpp"
#include "backend/scene/internal/parser/particle/Animation.hpp"
#include "backend/scene/internal/particle/include/particle/ParticleSystem.h"
#include "backend/scene/internal/scene/include/scene/Scene.h"
#include "utils/Algorism.h"

#include <cassert>
#include <cmath>
#include <memory>

namespace
{
using wallpaper::Particle;
using wallpaper::ParticleInstance;
using wallpaper::ParticleRawGenSpecOp;
using wallpaper::ParticleSubSystem;
using wallpaper::Scene;
using wallpaper::SceneMesh;
using wallpaper::WPParticleParser;
namespace wpscene = wallpaper::wpscene;

class DummyRawGener final : public wallpaper::IParticleRawGener {
public:
    void GenGLData(std::span<const std::unique_ptr<ParticleInstance>>, SceneMesh&,
                   ParticleRawGenSpecOp&) override {}
};

bool Near(float lhs, float rhs, float epsilon = 0.0001f) {
    return std::abs(lhs - rhs) <= epsilon;
}

std::unique_ptr<ParticleSubSystem> MakeSubsystem(Scene& scene, ParticleSubSystem::SpawnType type,
                                                 double rate = 1.0, uint32_t maxcount = 8,
                                                 uint32_t max_instances = 1) {
    return std::make_unique<ParticleSubSystem>(
        *scene.paritileSys,
        std::make_shared<SceneMesh>(true),
        maxcount,
        rate,
        max_instances,
        1.0,
        type,
        [](const Particle&, const wallpaper::ParticleRawGenSpec&) {});
}

wpscene::Emitter MakeBoxEmitter(float rate, uint32_t instantaneous = 0) {
    wpscene::Emitter emitter;
    emitter.name          = "boxrandom";
    emitter.rate          = rate;
    emitter.instantaneous = instantaneous;
    emitter.distancemin   = { 1.0f, 1.0f, 1.0f };
    emitter.distancemax   = { 1.0f, 1.0f, 1.0f };
    emitter.directions    = { 1.0f, 1.0f, 1.0f };
    emitter.speedmin      = 0.0f;
    emitter.speedmax      = 0.0f;
    return emitter;
}

void TestChildInheritsOnlyLayerOpacityAndTint() {
    Scene scene;
    scene.paritileSys->gener = std::make_unique<DummyRawGener>();
    scene.PassFrameTime(1.0);

    auto child = MakeSubsystem(scene, ParticleSubSystem::SpawnType::STATIC);
    child->AddEmitter(WPParticleParser::genParticleEmittOp(MakeBoxEmitter(1.0f, 1)));

    wpscene::Particle child_particle;
    child_particle.initializers.push_back(
        nlohmann::json { { "name", "colorrandom" },
                         { "min", "64 128 192" },
                         { "max", "64 128 192" } });

    wpscene::ParticleInstanceoverride root_override;
    root_override.enabled    = true;
    root_override.alpha      = 0.35f;
    root_override.count      = 7.0f;
    root_override.lifetime   = 2.0f;
    root_override.rate       = 3.0f;
    root_override.speed      = 4.0f;
    root_override.size       = 5.0f;
    root_override.overColorn = true;
    root_override.colorn     = { 0.9f, 0.1f, 0.2f };
    root_override.controlpointOffsets[0] = std::array<float, 3> { 8.0f, 9.0f, 10.0f };

    const auto root_result =
        wallpaper::ResolveParticleSubsystemOverride(root_override, false);
    assert(root_result.count == 7.0f && root_result.lifetime == 2.0f &&
           root_result.rate == 3.0f && root_result.speed == 4.0f && root_result.size == 5.0f);
    assert(root_result.controlpointOffsets[0].has_value());

    const auto child_override =
        wallpaper::ResolveParticleSubsystemOverride(root_override, true);
    assert(child_override.enabled);
    assert(Near(child_override.alpha, root_override.alpha));
    assert(child_override.overColorn);
    assert(child_override.colorn == root_override.colorn);
    assert(child_override.count == 1.0f);
    assert(child_override.lifetime == 1.0f);
    assert(child_override.rate == 1.0f);
    assert(child_override.speed == 1.0f);
    assert(child_override.size == 1.0f);
    assert(! child_override.controlpointOffsets[0].has_value());

    wallpaper::LoadParticleInitializers(*child, child_particle, child_override);
    child->Emitt();

    assert(child->InstanceCount() == 1);
    const auto* instance = child->InstanceAt(0);
    assert(instance != nullptr);
    assert(instance->Particles().size() == 1);
    const auto& particle = instance->Particles().front();

    assert(Near(particle.color.x(), root_override.colorn[0]));
    assert(Near(particle.color.y(), root_override.colorn[1]));
    assert(Near(particle.color.z(), root_override.colorn[2]));
    assert(Near(particle.alpha, root_override.alpha));
}

void TestStaticChildOnlyAllocatesOneInstance() {
    Scene scene;
    scene.paritileSys->gener = std::make_unique<DummyRawGener>();
    scene.PassFrameTime(1.0);

    auto parent = MakeSubsystem(scene, ParticleSubSystem::SpawnType::STATIC);
    auto child  = MakeSubsystem(scene, ParticleSubSystem::SpawnType::STATIC, 1.0, 4, 4);
    child->AddEmitter(WPParticleParser::genParticleEmittOp(MakeBoxEmitter(1.0f, 1)));
    auto* child_ptr = child.get();
    parent->AddChild(std::move(child));

    parent->Emitt();
    parent->Emitt();
    parent->Emitt();

    assert(child_ptr->InstanceCount() == 1);
}

void TestRuntimeSizeOverrideDoesNotCompound() {
    Scene scene;
    scene.paritileSys->gener = std::make_unique<DummyRawGener>();
    scene.PassFrameTime(1.0);

    auto subsystem = MakeSubsystem(scene, ParticleSubSystem::SpawnType::STATIC);
    subsystem->AddEmitter(WPParticleParser::genParticleEmittOp(MakeBoxEmitter(1.0f, 1)));

    wpscene::Particle particle_def;
    particle_def.initializers.push_back(
        nlohmann::json { { "name", "sizerandom" }, { "min", 10.0f }, { "max", 10.0f } });
    wallpaper::LoadParticleInitializers(*subsystem, particle_def, {});

    subsystem->Emitt();
    const auto* instance = subsystem->InstanceAt(0);
    assert(instance != nullptr);
    assert(instance->Particles().size() == 1);
    assert(Near(instance->Particles().front().size, 10.0f));

    subsystem->SetRuntimeSizeReference(1.0f);
    subsystem->SetRuntimeSizeOverride(2.0f);
    assert(Near(subsystem->InstanceAt(0)->Particles().front().size, 20.0f));

    subsystem->SetRuntimeSizeOverride(3.0f);
    assert(Near(subsystem->InstanceAt(0)->Particles().front().size, 30.0f));
}

void TestRuntimeRateOverridePropagatesToChild() {
    Scene scene;
    scene.paritileSys->gener = std::make_unique<DummyRawGener>();
    scene.PassFrameTime(0.5);

    auto parent = MakeSubsystem(scene, ParticleSubSystem::SpawnType::STATIC);
    auto child  = MakeSubsystem(scene, ParticleSubSystem::SpawnType::STATIC, 1.0, 8, 1);
    child->AddEmitter(WPParticleParser::genParticleEmittOp(MakeBoxEmitter(1.0f, 1)));
    auto* child_ptr = child.get();
    parent->AddChild(std::move(child));

    parent->SetRuntimeRateOverride(4.0f);
    parent->Emitt();

    assert(Near(static_cast<float>(child_ptr->Rate()), 4.0f));
    assert(child_ptr->InstanceCount() == 1);
    assert(child_ptr->InstanceAt(0)->Particles().size() == 1);
    assert(Near(child_ptr->InstanceAt(0)->Particles().front().lifetime, -1.0f));
}

void TestPaddedSpriteSheetUsesContentRegion() {
    wallpaper::ImageHeader header;
    header.width     = 8;
    header.height    = 8;
    header.mapWidth  = 7;
    header.mapHeight = 7;
    header.isSprite  = true;

    wallpaper::SpriteFrame frame;
    frame.width  = 4.0f;
    frame.height = 4.0f;

    const auto resolution = wallpaper::ResolvePaddedSpriteSheetResolution(header, frame);
    assert(resolution[0] == 8);
    assert(resolution[1] == 8);
    assert(resolution[2] == 4);
    assert(resolution[3] == 4);
}
void TestDragForceMatchesAuthoredStrength() {
    assert(std::abs(wallpaper::algorism::DragForce(4.0, 0.25, 2.0) + 2.0) < 1e-9);

    const Eigen::Vector3d velocity { 3.0, 4.0, 0.0 };
    const auto drag = wallpaper::algorism::DragForce(velocity, 0.5, 1.0);
    assert((drag - Eigen::Vector3d { -1.5, -2.0, 0.0 }).norm() < 1e-9);
}

void TestRandomFrameUsesStableSpawnRandom() {
    Particle low;
    low.random = -1.0f;
    assert(wallpaper::ResolveParticleRandomFrameLifetime(low) == 0.0f);

    Particle selected;
    selected.random = 0.375f;
    assert(Near(wallpaper::ResolveParticleRandomFrameLifetime(selected), 0.375f));

    Particle high;
    high.random = 1.0f;
    const float upper = wallpaper::ResolveParticleRandomFrameLifetime(high);
    assert(upper < 1.0f && upper > 0.99f);

    Scene scene;
    scene.paritileSys->gener = std::make_unique<DummyRawGener>();
    scene.PassFrameTime(1.0);

    auto subsystem = MakeSubsystem(scene, ParticleSubSystem::SpawnType::STATIC, 1.0, 8);
    subsystem->AddEmitter(WPParticleParser::genParticleEmittOp(MakeBoxEmitter(1.0f, 8)));
    subsystem->Emitt();

    assert(subsystem->InstanceCount() == 1);
    const auto particles = subsystem->InstanceAt(0)->Particles();
    assert(particles.size() == 8);

    bool differs_from_first = false;
    const float first = particles.front().random;
    for (const auto& particle : particles) {
        assert(particle.random >= 0.0f && particle.random < 1.0f);
        assert(Near(wallpaper::ResolveParticleRandomFrameLifetime(particle), particle.random));
        differs_from_first = differs_from_first || particle.random != first;
    }
    assert(differs_from_first);
}

void TestSimulationRateDoesNotChangeEmitterCadence() {
    Scene scene;
    scene.paritileSys->gener = std::make_unique<DummyRawGener>();
    scene.PassFrameTime(1.0);

    auto slow = MakeSubsystem(scene, ParticleSubSystem::SpawnType::STATIC, 0.5, 16);
    auto fast = MakeSubsystem(scene, ParticleSubSystem::SpawnType::STATIC, 2.0, 16);
    slow->AddEmitter(WPParticleParser::genParticleEmittOp(MakeBoxEmitter(4.0f)));
    fast->AddEmitter(WPParticleParser::genParticleEmittOp(MakeBoxEmitter(4.0f)));

    slow->Emitt();
    fast->Emitt();

    const auto slow_particles = slow->InstanceAt(0)->Particles();
    const auto fast_particles = fast->InstanceAt(0)->Particles();
    assert(slow_particles.size() == 4);
    assert(fast_particles.size() == 4);
    assert(Near(slow_particles.front().lifetime, 0.5f));
    assert(Near(fast_particles.front().lifetime, -1.0f));
}

void TestWorldSpaceGravityUsesOwnerBasis() {
    const nlohmann::json movement = {
        { "name", "movement" },
        { "drag", 0.0f },
        { "gravity", std::array<float, 3> { 0.0f, -10.0f, 0.0f } },
    };
    auto movement_operator = WPParticleParser::genParticleOperatorOp(movement, {});

    std::array<Particle, 1> local_particles {};
    wallpaper::ParticleInfo local_info {
        .particles     = local_particles,
        .controlpoints = {},
        .world_space   = false,
        .time          = 0.0,
        .time_pass     = 1.0,
    };
    movement_operator(local_info);
    assert((local_particles.front().velocity - Eigen::Vector3f { 0.0f, -10.0f, 0.0f }).norm()
           < 0.0001f);

    const Eigen::Matrix3d world_from_local =
        Eigen::AngleAxisd(M_PI / 2.0, Eigen::Vector3d::UnitZ()).toRotationMatrix();
    std::array<Particle, 1> world_particles {};
    wallpaper::ParticleInfo world_info {
        .particles            = world_particles,
        .controlpoints        = {},
        .world_from_local_dir = world_from_local,
        .local_from_world_dir = world_from_local.inverse(),
        .world_space          = true,
        .time                 = 0.0,
        .time_pass            = 1.0,
    };
    movement_operator(world_info);
    assert((world_particles.front().velocity - Eigen::Vector3f { -10.0f, 0.0f, 0.0f }).norm()
           < 0.0001f);

    const Eigen::Vector3d restored_world_velocity =
        world_from_local * world_particles.front().velocity.cast<double>();
    assert((restored_world_velocity - Eigen::Vector3d { 0.0, -10.0, 0.0 }).norm() < 0.0001);
}

} // namespace

int main() {
    {
        Scene scene;
        scene.paritileSys->gener = std::make_unique<DummyRawGener>();
        auto subsystem = MakeSubsystem(scene, ParticleSubSystem::SpawnType::STATIC);
        double simulated = 0;
        int emitter_calls = 0;
        subsystem->AddEmitter([&](auto&, auto&, auto, uint32_t, double dt, const Particle*) {
            simulated += dt;
            ++emitter_calls;
        });
        scene.paritileSys->subsystems.push_back(std::move(subsystem));
        for (int frame = 0; frame < 5; ++frame) {
            scene.PassFrameTime(0.2); // Continuous 5 FPS playback, not a one-off stall.
            scene.paritileSys->Emitt();
        }
        assert(std::abs(simulated - 1.0) < 1e-9);
        assert(emitter_calls == 5); // Preserve one-per-frame emitter semantics.
        assert(scene.frameTime == 0.2 && std::abs(scene.elapsingTime - 1.0) < 1e-9);
    }
    TestChildInheritsOnlyLayerOpacityAndTint();
    TestStaticChildOnlyAllocatesOneInstance();
    TestRuntimeSizeOverrideDoesNotCompound();
    TestRuntimeRateOverridePropagatesToChild();
    TestPaddedSpriteSheetUsesContentRegion();
    TestDragForceMatchesAuthoredStrength();
    TestRandomFrameUsesStableSpawnRandom();
    TestSimulationRateDoesNotChangeEmitterCadence();
    TestWorldSpaceGravityUsesOwnerBasis();

    // P1 initializers: hsvcolorrandom, colorlist, positionoffsetrandom,
    // mapsequencebetweencontrolpoints.
    {
        std::vector<wallpaper::ParticleControlpoint> cps(2);
        cps[0].offset = { 0.0, 0.0, 0.0 };
        cps[1].offset = { 100.0, 0.0, 0.0 };
        wallpaper::ParticleInitInfo init_info {
            .duration      = 0.0,
            .controlpoints = cps,
            .sequence      = 0,
        };

        auto hsv_op = WPParticleParser::genParticleInitOp(nlohmann::json {
            { "name", "hsvcolorrandom" },
            { "min", "120 1 1" },
            { "max", "120 1 1" },
        });
        Particle p_hsv {};
        hsv_op(p_hsv, init_info);
        assert(Near(p_hsv.color.x(), 0.0f));
        assert(Near(p_hsv.color.y(), 1.0f));
        assert(Near(p_hsv.color.z(), 0.0f));

        auto list_op = WPParticleParser::genParticleInitOp(nlohmann::json {
            { "name", "colorlist" },
            { "random", false },
            { "colors", nlohmann::json::array({ "255 0 0", "0 0 255" }) },
        });
        Particle p_list0 {}, p_list1 {};
        init_info.sequence = 0;
        list_op(p_list0, init_info);
        init_info.sequence = 1;
        list_op(p_list1, init_info);
        assert(Near(p_list0.color.x(), 1.0f) && Near(p_list0.color.z(), 0.0f));
        assert(Near(p_list1.color.x(), 0.0f) && Near(p_list1.color.z(), 1.0f));

        auto offset_op = WPParticleParser::genParticleInitOp(nlohmann::json {
            { "name", "positionoffsetrandom" },
            { "min", "10 -5 2" },
            { "max", "10 -5 2" },
        });
        Particle p_off {};
        offset_op(p_off, init_info);
        assert(Near(p_off.position.x(), 10.0f));
        assert(Near(p_off.position.y(), -5.0f));
        assert(Near(p_off.position.z(), 2.0f));

        auto between_op = WPParticleParser::genParticleInitOp(nlohmann::json {
            { "name", "mapsequencebetweencontrolpoints" },
            { "controlpointstart", 0 },
            { "controlpointend", 1 },
            { "count", 3 },
            { "limitbehavior", "clamp" },
        });
        Particle p_mid {};
        init_info.sequence = 1;
        between_op(p_mid, init_info);
        assert(Near(p_mid.position.x(), 50.0f));
        Particle p_clamped {};
        init_info.sequence = 9;
        between_op(p_clamped, init_info);
        assert(Near(p_clamped.position.x(), 100.0f));
    }

    // P1 operators: capvelocity, maintaindistancetocontrolpoint, reducemovementnearcontrolpoint,
    // collisionplane, collisionsphere, collisionbounds.
    {
        wpscene::ParticleInstanceoverride over;
        std::vector<wallpaper::ParticleControlpoint> cps(1);
        cps[0].offset = { 0.0, 0.0, 0.0 };

        auto cap_op = WPParticleParser::genParticleOperatorOp(
            nlohmann::json { { "name", "capvelocity" }, { "minspeed", 10.0f }, { "maxspeed", 50.0f } },
            over);
        std::vector<Particle> cap_particles(2);
        cap_particles[0].velocity = { 100.0f, 0.0f, 0.0f };
        cap_particles[1].velocity = { 2.0f, 0.0f, 0.0f };
        cap_op(wallpaper::ParticleInfo {
            .particles     = cap_particles,
            .controlpoints = cps,
            .time          = 0.0,
            .time_pass     = 0.1,
        });
        assert(Near(cap_particles[0].velocity.x(), 50.0f));
        assert(Near(cap_particles[1].velocity.x(), 10.0f));

        auto maintain_op = WPParticleParser::genParticleOperatorOp(
            nlohmann::json { { "name", "maintaindistancetocontrolpoint" },
                             { "controlpoint", 0 },
                             { "distancemin", 20.0f },
                             { "distancemax", 40.0f },
                             { "strength", 1.0f } },
            over);
        std::vector<Particle> dist_particles(2);
        dist_particles[0].position = { 80.0f, 0.0f, 0.0f };
        dist_particles[1].position = { 5.0f, 0.0f, 0.0f };
        maintain_op(wallpaper::ParticleInfo {
            .particles     = dist_particles,
            .controlpoints = cps,
            .time          = 0.0,
            .time_pass     = 0.1,
        });
        assert(Near(dist_particles[0].position.x(), 40.0f));
        assert(Near(dist_particles[1].position.x(), 20.0f));

        auto reduce_op = WPParticleParser::genParticleOperatorOp(
            nlohmann::json { { "name", "reducemovementnearcontrolpoint" },
                             { "controlpoint", 0 },
                             { "distance", 100.0f },
                             { "strength", 1.0f } },
            over);
        std::vector<Particle> reduce_particles(2);
        reduce_particles[0].position = { 0.0f, 0.0f, 0.0f };
        reduce_particles[0].velocity = { 10.0f, 0.0f, 0.0f };
        reduce_particles[1].position = { 200.0f, 0.0f, 0.0f };
        reduce_particles[1].velocity = { 10.0f, 0.0f, 0.0f };
        reduce_op(wallpaper::ParticleInfo {
            .particles     = reduce_particles,
            .controlpoints = cps,
            .time          = 0.0,
            .time_pass     = 0.5,
        });
        assert(Near(reduce_particles[0].velocity.x(), 5.0f));
        assert(Near(reduce_particles[1].velocity.x(), 10.0f));

        auto plane_op = WPParticleParser::genParticleOperatorOp(
            nlohmann::json { { "name", "collisionplane" },
                             { "plane", "0 1 0" },
                             { "distance", 0.0f },
                             { "bounce", 0.5f },
                             { "behavior", "bounce" } },
            over);
        std::vector<Particle> plane_particles(1);
        plane_particles[0].position = { 0.0f, -4.0f, 0.0f };
        plane_particles[0].velocity = { 10.0f, -20.0f, 0.0f };
        plane_op(wallpaper::ParticleInfo {
            .particles     = plane_particles,
            .controlpoints = cps,
            .time          = 0.0,
            .time_pass     = 0.1,
        });
        assert(Near(plane_particles[0].position.y(), 0.0f));
        assert(Near(plane_particles[0].velocity.y(), 10.0f));

        auto sphere_op = WPParticleParser::genParticleOperatorOp(
            nlohmann::json { { "name", "collisionsphere" },
                             { "origin", "0 0 0" },
                             { "radius", 10.0f },
                             { "bounce", 1.0f } },
            over);
        std::vector<Particle> sphere_particles(1);
        sphere_particles[0].position = { 5.0f, 0.0f, 0.0f };
        sphere_particles[0].velocity = { -8.0f, 0.0f, 0.0f };
        sphere_op(wallpaper::ParticleInfo {
            .particles     = sphere_particles,
            .controlpoints = cps,
            .time          = 0.0,
            .time_pass     = 0.1,
        });
        assert(Near(sphere_particles[0].position.x(), 10.0f));
        assert(Near(sphere_particles[0].velocity.x(), 8.0f));

        auto bounds_wrap_op = WPParticleParser::genParticleOperatorOp(
            nlohmann::json { { "name", "collisionbounds" },
                             { "boundsmin", "-10 -10 -10" },
                             { "boundsmax", "10 10 10" },
                             { "behavior", "wrap" } },
            over);
        std::vector<Particle> wrap_particles(1);
        wrap_particles[0].position = { 12.0f, 0.0f, 0.0f };
        bounds_wrap_op(wallpaper::ParticleInfo {
            .particles     = wrap_particles,
            .controlpoints = cps,
            .time          = 0.0,
            .time_pass     = 0.1,
        });
        assert(Near(wrap_particles[0].position.x(), -8.0f));
    }

    // P1 batch 2: remapinitialvalue, inheritcontrolpointvelocity,
    // maintaindistancebetweencontrolpoints, boids, remapvalue.
    {
        std::vector<wallpaper::ParticleControlpoint> cps(2);
        cps[0].offset = { 0.0, 0.0, 0.0 };
        cps[1].offset = { 100.0, 0.0, 0.0 };

        auto remap_init = WPParticleParser::genParticleInitOp(nlohmann::json {
            { "name", "remapinitialvalue" },
            { "source", "size" },
            { "target", "alpha" },
            { "sourcemin", 10.0f },
            { "sourcemax", 20.0f },
            { "targetmin", 0.2f },
            { "targetmax", 0.8f },
        });
        Particle p_remap {};
        p_remap.size = 15.0f;
        wallpaper::ParticleInitInfo init_info {
            .duration      = 0.0,
            .controlpoints = cps,
            .sequence      = 0,
        };
        remap_init(p_remap, init_info);
        assert(Near(p_remap.alpha, 0.5f));

        auto inherit_cp = WPParticleParser::genParticleInitOp(nlohmann::json {
            { "name", "inheritcontrolpointvelocity" },
            { "controlpoint", 0 },
            { "scale", 0.5f },
        });
        Particle p_cp0 {}, p_cp1 {};
        inherit_cp(p_cp0, init_info);
        cps[0].offset      = { 20.0, 0.0, 0.0 };
        init_info.duration = 0.5;
        inherit_cp(p_cp1, init_info);
        // CP moved +20 in 0.5s => velocity +40, scaled by 0.5 => +20.
        assert(Near(p_cp1.velocity.x(), 20.0f));

        wpscene::ParticleInstanceoverride over;
        cps[0].offset = { 0.0, 0.0, 0.0 };
        cps[1].offset = { 100.0, 0.0, 0.0 };
        auto between_dist_op = WPParticleParser::genParticleOperatorOp(
            nlohmann::json { { "name", "maintaindistancebetweencontrolpoints" },
                             { "controlpointstart", 0 },
                             { "controlpointend", 1 },
                             { "distancemin", 10.0f },
                             { "distancemax", 30.0f },
                             { "strength", 1.0f } },
            over);
        std::vector<Particle> seg_particles(2);
        seg_particles[0].position = { 50.0f, 60.0f, 0.0f };
        seg_particles[1].position = { 50.0f, 2.0f, 0.0f };
        between_dist_op(wallpaper::ParticleInfo {
            .particles     = seg_particles,
            .controlpoints = cps,
            .time          = 0.0,
            .time_pass     = 0.1,
        });
        assert(Near(seg_particles[0].position.y(), 30.0f));
        assert(Near(seg_particles[1].position.y(), 10.0f));

        auto boids_op = WPParticleParser::genParticleOperatorOp(
            nlohmann::json { { "name", "boids" },
                             { "distancemin", 20.0f },
                             { "distancemax", 100.0f },
                             { "separation", 1.0f },
                             { "alignment", 0.0f },
                             { "cohesion", 0.0f },
                             { "strength", 50.0f },
                             { "maxspeed", 100.0f } },
            over);
        std::vector<Particle> boids_particles(2);
        boids_particles[0].position = { 0.0f, 0.0f, 0.0f };
        boids_particles[1].position = { 5.0f, 0.0f, 0.0f };
        boids_op(wallpaper::ParticleInfo {
            .particles     = boids_particles,
            .controlpoints = cps,
            .time          = 0.0,
            .time_pass     = 0.2,
        });
        // Too close (< 20): particle 0 separates toward -X, particle 1 toward +X.
        assert(boids_particles[0].velocity.x() < -5.0f);
        assert(boids_particles[1].velocity.x() > 5.0f);

        auto remap_op = WPParticleParser::genParticleOperatorOp(
            nlohmann::json { { "name", "remapvalue" },
                             { "source", "speed" },
                             { "target", "size" },
                             { "sourcemin", 0.0f },
                             { "sourcemax", 100.0f },
                             { "targetmin", 10.0f },
                             { "targetmax", 50.0f } },
            over);
        std::vector<Particle> remap_particles(1);
        remap_particles[0].velocity = { 50.0f, 0.0f, 0.0f };
        remap_op(wallpaper::ParticleInfo {
            .particles     = remap_particles,
            .controlpoints = cps,
            .time          = 0.0,
            .time_pass     = 0.1,
        });
        assert(Near(remap_particles[0].size, 30.0f));
    }
    {
        // Inherit value from event (initializer + operator) and collisionquad operator.
        std::array<wallpaper::ParticleControlpoint, 8> cps {};
        wpscene::ParticleInstanceoverride   over;

        Particle parent_p;
        parent_p.color    = { 0.25f, 0.5f, 0.75f };
        parent_p.alpha    = 0.6f;
        parent_p.size     = 40.0f;
        parent_p.velocity = { 10.0f, -20.0f, 0.0f };

        auto inherit_init_color = WPParticleParser::genParticleInitOp(
            nlohmann::json { { "name", "inheritinitialvaluefromevent" },
                             { "operation", "setcolor" } });
        auto inherit_init_size = WPParticleParser::genParticleInitOp(
            nlohmann::json { { "name", "inheritinitialvaluefromevent" },
                             { "operation", "multiplysize" },
                             { "scale", 0.5f } });
        Particle child_p;
        child_p.size      = 2.0f;
        child_p.init.size = 2.0f;
        wallpaper::ParticleInitInfo init_info {
            .duration      = 0.1,
            .controlpoints = cps,
            .sequence      = 0,
            .event_parent  = &parent_p,
        };
        inherit_init_color(child_p, init_info);
        inherit_init_size(child_p, init_info);
        assert(Near(child_p.color.x(), 0.25f) && Near(child_p.color.y(), 0.5f) &&
               Near(child_p.color.z(), 0.75f));
        assert(Near(child_p.init.color.x(), 0.25f));
        // 2.0 * (40.0 * 0.5) = 40.0
        assert(Near(child_p.size, 40.0f));
        assert(Near(child_p.init.size, 40.0f));

        // Operator continuously tracks parent particle changes.
        parent_p.color = { 0.9f, 0.1f, 0.2f };
        auto inherit_op = WPParticleParser::genParticleOperatorOp(
            nlohmann::json { { "name", "inheritvaluefromevent" },
                             { "channel", "color" },
                             { "operation", "replace" } },
            over);
        std::vector<Particle> child_vec { child_p };
        inherit_op(wallpaper::ParticleInfo {
            .particles     = child_vec,
            .controlpoints = cps,
            .time          = 0.0,
            .time_pass     = 0.1,
            .event_parent  = &parent_p,
        });
        assert(Near(child_vec[0].color.x(), 0.9f) && Near(child_vec[0].color.y(), 0.1f) &&
               Near(child_vec[0].color.z(), 0.2f));

        // collisionquad: hits particle inside quad bounds, ignores particle outside bounds.
        auto quad_op = WPParticleParser::genParticleOperatorOp(
            nlohmann::json { { "name", "collisionquad" },
                             { "origin", { 0.0f, 0.0f, 0.0f } },
                             { "size", { 100.0f, 100.0f } },
                             { "plane", { 0.0f, 1.0f, 0.0f } },
                             { "bounce", 0.5f },
                             { "behavior", "bounce" } },
            over);
        std::vector<Particle> quad_particles(2);
        // Inside [-50, 50] x [-50, 50] on XZ plane, slightly below y=0 moving downward.
        quad_particles[0].position = { 10.0f, -2.0f, 5.0f };
        quad_particles[0].velocity = { 0.0f, -20.0f, 0.0f };
        // Outside quad X bounds (x = 80 > 50): should pass through untouched.
        quad_particles[1].position = { 80.0f, -2.0f, 5.0f };
        quad_particles[1].velocity = { 0.0f, -20.0f, 0.0f };
        quad_op(wallpaper::ParticleInfo {
            .particles     = quad_particles,
            .controlpoints = cps,
            .time          = 0.0,
            .time_pass     = 0.1,
        });
        assert(Near(quad_particles[0].position.y(), 0.0f));
        assert(Near(quad_particles[0].velocity.y(), 10.0f));
        assert(Near(quad_particles[1].position.y(), -2.0f));
        assert(Near(quad_particles[1].velocity.y(), -20.0f));
    }
    {
        // layerimage emitter (sample color/alpha + threshold filtering) and collisionmodel capsule.
        std::array<wallpaper::ParticleControlpoint, 8> cps {};
        wpscene::ParticleInstanceoverride              over;

        wpscene::Emitter layer_em;
        layer_em.name          = "layerimage";
        layer_em.rate          = 10.0f;
        layer_em.instantaneous = 4;
        layer_em.alphathreshold = 0.5f;
        layer_em.inheritcolor  = true;
        layer_em.layer_samples = {
            { 12.0f, -8.0f, 0.2f, 0.4f, 0.8f, 0.9f },  // valid (alpha >= 0.5)
            { 99.0f, 99.0f, 1.0f, 0.0f, 0.0f, 0.1f },  // filtered out (alpha < 0.5)
        };
        auto                  emit_op = WPParticleParser::genParticleEmittOp(layer_em);
        std::vector<Particle> ps;
        std::vector<wallpaper::ParticleInitOp> inis;
        emit_op(ps, inis, cps, 8, 0.1, nullptr);
        assert(ps.size() == 4);
        for (const auto& p : ps) {
            assert(Near(p.position.x(), 12.0f) && Near(p.position.y(), -8.0f));
            assert(Near(p.color.x(), 0.2f) && Near(p.color.y(), 0.4f) && Near(p.color.z(), 0.8f));
            assert(Near(p.alpha, 0.9f));
        }

        // collisionmodel capsule centered at origin, radius=20, height=100 (axis segment y in [-30, 30]).
        auto model_op = WPParticleParser::genParticleOperatorOp(
            nlohmann::json { { "name", "collisionmodel" },
                             { "origin", { 0.0f, 0.0f, 0.0f } },
                             { "radius", 20.0f },
                             { "height", 100.0f },
                             { "bounce", 0.5f },
                             { "behavior", "bounce" } },
            over);
        std::vector<Particle> cap_particles(2);
        // Inside capsule near y=15, x=5: should be pushed out to x=20 and velocity X reflected.
        cap_particles[0].position = { 5.0f, 15.0f, 0.0f };
        cap_particles[0].velocity = { -10.0f, 0.0f, 0.0f };
        // Outside capsule at x=30, y=15: untouched.
        cap_particles[1].position = { 30.0f, 15.0f, 0.0f };
        cap_particles[1].velocity = { -10.0f, 0.0f, 0.0f };
        model_op(wallpaper::ParticleInfo {
            .particles     = cap_particles,
            .controlpoints = cps,
            .time          = 0.0,
            .time_pass     = 0.1,
        });
        assert(Near(cap_particles[0].position.x(), 20.0f));
        assert(Near(cap_particles[0].velocity.x(), 5.0f));
        assert(Near(cap_particles[1].position.x(), 30.0f));
        assert(Near(cap_particles[1].velocity.x(), -10.0f));
    }
    return 0;
}
