#pragma once
struct V3 { float x, y, z; };
struct Matrix { V3 right; float p0; V3 fwd; float p1; V3 up; float p2; V3 pos; float p3; }; // = RwMatrix

void PhysInit();
// bones = matriks dunia semua tulang NPC, ids = nodeID tiap tulang
bool PhysStart(const Matrix* bones, const int* ids, int count, float floorZ, V3 player, V3 playerVel);
void PhysStep(V3 player, float dt);
void PhysBone(int i, Matrix& out); // matriks baru untuk tulang ke-i
V3   PhysRoot();                   // posisi pinggul ragdoll
void PhysStop();
