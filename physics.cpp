#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/BroadPhase/ObjectVsBroadPhaseLayerFilterTable.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include "physics.h"

using namespace JPH;

static constexpr ObjectLayer STATIC = 0, MOVING = 1;

static BroadPhaseLayerInterfaceTable* bpLayers;
static ObjectLayerPairFilterTable* pairFilter;
static ObjectVsBroadPhaseLayerFilterTable* bpFilter;
static TempAllocatorImpl* tempAlloc;
static JobSystemSingleThreaded* jobs;
static PhysicsSystem* physics;
static ShapeRefC capsule;
static BodyID npcBody, playerBody, floorBody;

void PhysInit()
{
    RegisterDefaultAllocator();
    Factory::sInstance = new Factory();
    RegisterTypes();

    tempAlloc = new TempAllocatorImpl(4 * 1024 * 1024);
    jobs = new JobSystemSingleThreaded(cMaxPhysicsJobs);

    bpLayers = new BroadPhaseLayerInterfaceTable(2, 2);
    bpLayers->MapObjectToBroadPhaseLayer(STATIC, BroadPhaseLayer(0));
    bpLayers->MapObjectToBroadPhaseLayer(MOVING, BroadPhaseLayer(1));
    pairFilter = new ObjectLayerPairFilterTable(2);
    pairFilter->EnableCollision(STATIC, MOVING);
    pairFilter->EnableCollision(MOVING, MOVING);
    bpFilter = new ObjectVsBroadPhaseLayerFilterTable(*bpLayers, 2, *pairFilter, 2);

    physics = new PhysicsSystem();
    physics->Init(64, 0, 64, 64, *bpLayers, *bpFilter, *pairFilter);
    physics->SetGravity(Vec3(0, 0, -9.81f)); // GTA: sumbu Z ke atas

    // Kapsul Jolt tegak di sumbu Y, diputar supaya tegak di sumbu Z
    capsule = RotatedTranslatedShapeSettings(Vec3::sZero(),
                  Quat::sRotation(Vec3::sAxisX(), 0.5f * JPH_PI),
                  new CapsuleShape(0.7f, 0.3f)).Create().Get();
}

void PhysStart(V3 npc, V3 player, V3 v)
{
    PhysStop();
    BodyInterface& bi = physics->GetBodyInterface();

    BodyCreationSettings floor(new BoxShape(Vec3(20, 20, 0.5f)),
        RVec3(npc.x, npc.y, npc.z - 1.5f), Quat::sIdentity(), EMotionType::Static, STATIC);
    floor.mFriction = 0.9f;
    floorBody = bi.CreateAndAddBody(floor, EActivation::DontActivate);

    BodyCreationSettings p(capsule, RVec3(player.x, player.y, player.z),
        Quat::sIdentity(), EMotionType::Kinematic, MOVING);
    playerBody = bi.CreateAndAddBody(p, EActivation::Activate);

    BodyCreationSettings n(capsule, RVec3(npc.x, npc.y, npc.z),
        Quat::sIdentity(), EMotionType::Dynamic, MOVING);
    n.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
    n.mMassPropertiesOverride.mMass = 70.0f;
    n.mFriction = 0.8f;
    n.mAngularDamping = 0.3f;
    n.mMotionQuality = EMotionQuality::LinearCast;
    npcBody = bi.CreateAndAddBody(n, EActivation::Activate);

    Vec3 vel(v.x, v.y, 0);
    if (vel.Length() > 12.0f) vel = vel.Normalized() * 12.0f;
    bi.SetLinearVelocity(npcBody, vel * 0.8f);
    bi.SetAngularVelocity(npcBody, Vec3::sAxisZ().Cross(vel) * 1.2f); // dorong sampai rebah
}

void PhysStep(V3 player, float dt)
{
    if (npcBody.IsInvalid()) return;
    physics->GetBodyInterface().MoveKinematic(playerBody,
        RVec3(player.x, player.y, player.z), Quat::sIdentity(), dt);
    physics->Update(dt, dt > 1.0f / 50.0f ? 2 : 1, tempAlloc, jobs);
}

void PhysGet(V3& pos, Quat4& rot)
{
    RVec3 p; Quat q;
    physics->GetBodyInterface().GetPositionAndRotation(npcBody, p, q);
    pos = { float(p.GetX()), float(p.GetY()), float(p.GetZ()) };
    rot = { q.GetX(), q.GetY(), q.GetZ(), q.GetW() };
}

void PhysStop()
{
    BodyInterface& bi = physics->GetBodyInterface();
    for (BodyID* id : { &npcBody, &playerBody, &floorBody })
    {
        if (id->IsInvalid()) continue;
        bi.RemoveBody(*id);
        bi.DestroyBody(*id);
        *id = BodyID();
    }
}
