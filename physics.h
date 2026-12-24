#pragma once
struct V3 { float x, y, z; };
struct Matrix { V3 right; float p0; V3 fwd; float p1; V3 up; float p2; V3 pos; float p3; }; // = RwMatrix

static constexpr int GRID = 17;           // titik tanah 17x17 (12 x 12 meter)
static constexpr float GRID_STEP = 0.75f; // jarak antar titik (meter)
struct Wall { V3 pos, normal; };
struct World { float x0, y0, z[GRID * GRID]; Wall walls[32]; int wallCount; };
struct Tune { float stiffness, joint, push; };

float PhysGround(float x, float y); // tinggi tanah hasil pindaian
void PhysInit();
// bones = matriks dunia semua tulang NPC, ids = nodeID tiap tulang
bool PhysStart(const Matrix* bones, const int* ids, int count, const World& world, V3 player, V3 playerVel, const Tune& tune);
void PhysStep(V3 player, float dt);
// blend 0 = pose fisika, 1 = tetap pose animasi yang sudah ada di inout
void PhysBone(int i, Matrix& inout, float blend);
V3   PhysRoot();                   // posisi pinggul ragdoll
void PhysStop();
