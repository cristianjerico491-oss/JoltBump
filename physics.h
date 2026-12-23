#pragma once
struct V3 { float x, y, z; };
struct Quat4 { float x, y, z, w; };

void PhysInit();
void PhysStart(V3 npc, V3 player, V3 playerVel);
void PhysStep(V3 player, float dt);
void PhysGet(V3& pos, Quat4& rot);
void PhysStop();
