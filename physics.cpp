#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Constraints/SwingTwistConstraint.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/BroadPhase/ObjectVsBroadPhaseLayerFilterTable.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include "physics.h"

using namespace JPH;

static constexpr ObjectLayer STATIC = 0, MOVING = 1, RAGDOLL = 2;

// Bagian: pinggul, dada, kepala, lengan atas/bawah kiri-kanan, paha/betis kiri-kanan
enum { PELVIS, CHEST, HEAD, LUARM, LFARM, RUARM, RFARM, LTHIGH, LSHIN, RTHIGH, RSHIN, PARTS };
struct Part { int parent, from, to; float radius, mass, cone; }; // from/to = nodeID SA
static const Part PART[PARTS] = {
    { -1,     2,  3, 0.13f, 12, 0 },
    { PELVIS, 3,  5, 0.15f, 22, 30 },
    { CHEST,  5,  7, 0.10f,  5, 35 },
    { CHEST,  32, 33, 0.055f, 2.5f, 80 },
    { LUARM,  33, 35, 0.045f, 2,    70 },
    { CHEST,  22, 23, 0.055f, 2.5f, 80 },
    { RUARM,  23, 25, 0.045f, 2,    70 },
    { PELVIS, 41, 42, 0.08f,  8,    55 },
    { LTHIGH, 42, 43, 0.06f,  5,    60 },
    { PELVIS, 51, 52, 0.08f,  8,    55 },
    { RTHIGH, 52, 53, 0.06f,  5,    60 },
};

static int PartOfBone(int id)
{
    switch (id)
    {
        case 3: case 4: case 21: case 31: case 201: case 301: case 302: return CHEST;
        case 5: case 6: case 7: case 8: return HEAD;
        case 32: return LUARM;  case 33: case 34: case 35: case 36: return LFARM;
        case 22: return RUARM;  case 23: case 24: case 25: case 26: return RFARM;
        case 41: return LTHIGH; case 42: case 43: case 44: return LSHIN;
        case 51: return RTHIGH; case 52: case 53: case 54: return RSHIN;
        default: return PELVIS;
    }
}

static BroadPhaseLayerInterfaceTable* bpLayers;
static ObjectLayerPairFilterTable* pairFilter;
static ObjectVsBroadPhaseLayerFilterTable* bpFilter;
static TempAllocatorImpl* tempAlloc;
static JobSystemSingleThreaded* jobs;
static PhysicsSystem* physics;
static ShapeRefC capsule; // kapsul CJ
static BodyID partBody[PARTS], playerBody, floorBody, wallBody[32];
static Constraint* joints[PARTS];
static constexpr int MAX_BONES = 64;
static Mat44 boneRel[MAX_BONES];
static int bonePart[MAX_BONES], boneCount;
static World saved;

float PhysGround(float x, float y)
{
    float fx = Clamp((x - saved.x0) / GRID_STEP, 0.0f, GRID - 1.001f);
    float fy = Clamp((y - saved.y0) / GRID_STEP, 0.0f, GRID - 1.001f);
    int ix = int(fx), iy = int(fy);
    float tx = fx - ix, ty = fy - iy;
    const float* z = &saved.z[iy * GRID + ix];
    float a = z[0] + (z[1] - z[0]) * tx;
    float b = z[GRID] + (z[GRID + 1] - z[GRID]) * tx;
    return a + (b - a) * ty;
}

// Pengaman: bagian badan yang menembus tanah didorong kembali ke atas
static void KeepAboveGround()
{
    BodyInterface& bi = physics->GetBodyInterface();
    for (int p = 0; p < PARTS; ++p)
    {
        if (partBody[p].IsInvalid()) continue;
        RVec3 c = bi.GetPosition(partBody[p]);
        float low = PhysGround(float(c.GetX()), float(c.GetY())) + PART[p].radius * 0.8f;
        if (c.GetZ() >= low) continue;
        bi.SetPosition(partBody[p], RVec3(c.GetX(), c.GetY(), low), EActivation::Activate);
        Vec3 v = bi.GetLinearVelocity(partBody[p]);
        if (v.GetZ() < 0) bi.SetLinearVelocity(partBody[p], Vec3(v.GetX() * 0.8f, v.GetY() * 0.8f, 0));
    }
}

void PhysInit()
{
    RegisterDefaultAllocator();
    Factory::sInstance = new Factory();
    RegisterTypes();

    tempAlloc = new TempAllocatorImpl(4 * 1024 * 1024);
    jobs = new JobSystemSingleThreaded(cMaxPhysicsJobs);

    bpLayers = new BroadPhaseLayerInterfaceTable(3, 2);
    bpLayers->MapObjectToBroadPhaseLayer(STATIC, BroadPhaseLayer(0));
    bpLayers->MapObjectToBroadPhaseLayer(MOVING, BroadPhaseLayer(1));
    bpLayers->MapObjectToBroadPhaseLayer(RAGDOLL, BroadPhaseLayer(1));
    pairFilter = new ObjectLayerPairFilterTable(3);
    pairFilter->EnableCollision(STATIC, MOVING);
    pairFilter->EnableCollision(MOVING, RAGDOLL); // bagian ragdoll tidak saling tabrak
    pairFilter->EnableCollision(STATIC, RAGDOLL);
    bpFilter = new ObjectVsBroadPhaseLayerFilterTable(*bpLayers, 2, *pairFilter, 3);

    physics = new PhysicsSystem();
    physics->Init(128, 0, 64, 64, *bpLayers, *bpFilter, *pairFilter);
    physics->SetGravity(Vec3(0, 0, -9.81f)); // GTA: sumbu Z ke atas

    // Kapsul Jolt tegak di sumbu Y, diputar supaya tegak di sumbu Z
    capsule = RotatedTranslatedShapeSettings(Vec3::sZero(),
                  Quat::sRotation(Vec3::sAxisX(), 0.5f * JPH_PI),
                  new CapsuleShape(0.7f, 0.3f)).Create().Get();
}

static Mat44 ToJolt(const Matrix& m)
{
    return Mat44(Vec4(m.right.x, m.right.y, m.right.z, 0), Vec4(m.fwd.x, m.fwd.y, m.fwd.z, 0),
                 Vec4(m.up.x, m.up.y, m.up.z, 0), Vec4(m.pos.x, m.pos.y, m.pos.z, 1));
}

bool PhysStart(const Matrix* bones, const int* ids, int count, const World& world, V3 player, V3 v, const Tune& tune)
{
    PhysStop();
    if (count > MAX_BONES) return false;
    BodyInterface& bi = physics->GetBodyInterface();

    auto find = [&](int id, Vec3& out) {
        for (int i = 0; i < count; ++i)
            if (ids[i] == id) { out = Vec3(bones[i].pos.x, bones[i].pos.y, bones[i].pos.z); return true; }
        return false;
    };
    Vec3 a[PARTS], b[PARTS];
    for (int p = 0; p < PARTS; ++p)
    {
        if (!find(PART[p].from, a[p]) || !find(PART[p].to, b[p])) return false;
        float len = (b[p] - a[p]).Length();
        if (!(len < 1.5f)) return false; // data tulang tidak masuk akal
    }

    saved = world;
    // Tanah: mesh segitiga dari tinggi permukaan game
    TriangleList tris;
    auto pt = [&](int x, int y) {
        return Float3(world.x0 + x * GRID_STEP, world.y0 + y * GRID_STEP, world.z[y * GRID + x]);
    };
    for (int y = 0; y < GRID - 1; ++y)
        for (int x = 0; x < GRID - 1; ++x)
        {
            tris.push_back(Triangle(pt(x, y), pt(x + 1, y), pt(x + 1, y + 1)));
            tris.push_back(Triangle(pt(x, y), pt(x + 1, y + 1), pt(x, y + 1)));
        }
    ShapeSettings::ShapeResult mesh = MeshShapeSettings(tris).Create();
    if (mesh.HasError()) return false;
    BodyCreationSettings ground(mesh.Get(), RVec3::sZero(), Quat::sIdentity(), EMotionType::Static, STATIC);
    ground.mFriction = 0.9f;
    floorBody = bi.CreateAndAddBody(ground, EActivation::DontActivate);

    // Tembok: balok tipis-tebal di belakang titik yang kena sinar
    for (int i = 0; i < world.wallCount && i < 32; ++i)
    {
        const Wall& w = world.walls[i];
        Vec3 n(w.normal.x, w.normal.y, 0);
        if (n.LengthSq() < 0.25f) continue;
        n = n.Normalized();
        Vec3 at = Vec3(w.pos.x, w.pos.y, w.pos.z) - 0.25f * n;
        BodyCreationSettings wall(new BoxShape(Vec3(0.25f, 0.6f, 1.2f)), RVec3(at),
            Quat::sFromTo(Vec3::sAxisX(), n), EMotionType::Static, STATIC);
        wallBody[i] = bi.CreateAndAddBody(wall, EActivation::DontActivate);
    }

    BodyCreationSettings pl(capsule, RVec3(player.x, player.y, player.z),
        Quat::sIdentity(), EMotionType::Kinematic, MOVING);
    playerBody = bi.CreateAndAddBody(pl, EActivation::Activate);

    Vec3 vel(v.x, v.y, 0);
    if (vel.Length() > 10.0f) vel = vel.Normalized() * 10.0f;

    for (int p = 0; p < PARTS; ++p)
    {
        Vec3 d = b[p] - a[p];
        float len = d.Length();
        Vec3 dir = len > 0.01f ? d / len : Vec3::sAxisZ();
        float r = PART[p].radius, half = max(0.5f * len - r, 0.02f);
        BodyCreationSettings s(new CapsuleShape(half, r), RVec3(a[p] + 0.5f * d),
            Quat::sFromTo(Vec3::sAxisY(), dir), EMotionType::Dynamic, RAGDOLL);
        s.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
        s.mMassPropertiesOverride.mMass = PART[p].mass;
        s.mFriction = 0.8f;
        s.mAngularDamping = 0.4f;
        s.mMotionQuality = EMotionQuality::LinearCast;
        partBody[p] = bi.CreateAndAddBody(s, EActivation::Activate);

        // badan atas didorong lebih kuat supaya jatuhnya terjungkal
        float push = (p == CHEST || p == HEAD) ? 1.3f : (p >= LTHIGH ? 0.5f : 0.9f);
        bi.SetLinearVelocity(partBody[p], vel * push * tune.push);

        int par = PART[p].parent;
        if (par < 0) continue;
        SwingTwistConstraintSettings j;
        j.mPosition1 = j.mPosition2 = RVec3(a[p]);
        j.mTwistAxis1 = j.mTwistAxis2 = dir;
        j.mPlaneAxis1 = j.mPlaneAxis2 = dir.GetNormalizedPerpendicular();
        j.mNormalHalfConeAngle = j.mPlaneHalfConeAngle = DegreesToRadians(Clamp(PART[p].cone * tune.joint, 2.0f, 110.0f));
        j.mTwistMinAngle = DegreesToRadians(-20.0f);
        j.mTwistMaxAngle = DegreesToRadians(20.0f);
        j.mMaxFrictionTorque = 2.0f;
        // "otot": motor yang menahan pose awal
        float torque = tune.stiffness * PART[p].mass * 6.0f;
        j.mSwingMotorSettings = j.mTwistMotorSettings = MotorSettings(3.0f, 1.0f);
        j.mSwingMotorSettings.SetTorqueLimit(torque);
        j.mTwistMotorSettings.SetTorqueLimit(torque);
        joints[p] = bi.CreateConstraint(&j, partBody[par], partBody[p]);
        physics->AddConstraint(joints[p]);
        if (torque > 0)
        {
            auto* st = static_cast<SwingTwistConstraint*>(joints[p]);
            st->SetSwingMotorState(EMotorState::Position);
            st->SetTwistMotorState(EMotorState::Position);
            st->SetTargetOrientationCS(Quat::sIdentity());
        }
    }

    boneCount = count;
    for (int i = 0; i < count; ++i)
    {
        bonePart[i] = PartOfBone(ids[i]);
        boneRel[i] = bi.GetWorldTransform(partBody[bonePart[i]]).InversedRotationTranslation() * ToJolt(bones[i]);
    }
    return true;
}

void PhysStep(V3 player, float dt)
{
    if (floorBody.IsInvalid()) return;
    physics->GetBodyInterface().MoveKinematic(playerBody,
        RVec3(player.x, player.y, player.z), Quat::sIdentity(), dt);
    physics->Update(dt, 2, tempAlloc, jobs);
    KeepAboveGround();
}

void PhysBone(int i, Matrix& out, float blend)
{
    if (i >= boneCount) return;
    Mat44 m = physics->GetBodyInterface().GetWorldTransform(partBody[bonePart[i]]) * boneRel[i];
    if (blend > 0)
    {
        Mat44 anim = ToJolt(out);
        Quat q = m.GetQuaternion().Normalized().SLERP(anim.GetQuaternion().Normalized(), blend);
        Vec3 pos = m.GetTranslation() * (1.0f - blend) + anim.GetTranslation() * blend;
        m = Mat44::sRotationTranslation(q.Normalized(), pos);
    }
    Vec3 r = m.GetAxisX(), f = m.GetAxisY(), u = m.GetAxisZ(), p = m.GetTranslation();
    out.right = { r.GetX(), r.GetY(), r.GetZ() };
    out.fwd   = { f.GetX(), f.GetY(), f.GetZ() };
    out.up    = { u.GetX(), u.GetY(), u.GetZ() };
    out.pos   = { p.GetX(), p.GetY(), p.GetZ() };
}

V3 PhysRoot()
{
    RVec3 p = physics->GetBodyInterface().GetCenterOfMassPosition(partBody[PELVIS]);
    return { float(p.GetX()), float(p.GetY()), float(p.GetZ()) };
}

void PhysStop()
{
    BodyInterface& bi = physics->GetBodyInterface();
    for (Constraint*& j : joints)
        if (j) { physics->RemoveConstraint(j); j = nullptr; }
    auto kill = [&](BodyID& id) {
        if (id.IsInvalid()) return;
        bi.RemoveBody(id);
        bi.DestroyBody(id);
        id = BodyID();
    };
    for (BodyID& id : partBody) kill(id);
    kill(playerBody);
    kill(floorBody);
    for (BodyID& id : wallBody) kill(id);
    boneCount = 0;
}
