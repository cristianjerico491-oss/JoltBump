#include <mod/amlmod.h>
#include <mod/logger.h>
#include <stdint.h>
#include <time.h>
#include <math.h>
#include <stdio.h>
#include <stdarg.h>
#include "physics.h"

MYMOD(com.user.joltbump, JoltBump, 0.3, User)
NEEDGAME(com.rockstargames.gtasa)

#define LOG_PATH "/storage/emulated/0/Android_unprotected/data/com.rockstargames.gtasa/mods/JoltBump.log"
static void Log(const char* fmt, ...)
{
    FILE* f = fopen(LOG_PATH, "a");
    if (!f) return;
    va_list a; va_start(a, fmt); vfprintf(f, fmt, a); va_end(a);
    fputc('\n', f); fclose(f);
}
static float debugTimer;

static void* (*FindPlayerPed)(int);
static void* (*FindPlayerVehicle)(int, bool);
static void* (*GetPed)(int);
static void (*UpdateRwMatrix)(const void*, void*); // CMatrix -> RwMatrix
static void (*UpdateRwFrame)(void*);

struct Pool { uint8_t* objects; uint8_t* flags; int size; };
static Pool** ppPedPool;

struct Matrix { V3 right; float p0; V3 fwd; float p1; V3 up; float p2; V3 pos; float p3; };
static Matrix* GetMatrix(void* ent) { return *(Matrix**)((uintptr_t)ent + 0x14); } // offset 32-bit

static void* victim = nullptr;
static int victimRef;
static Matrix original;
static float elapsed, cooldown;
static V3 lastPlayer;
static double lastTime;

static double Now()
{
    timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

static V3 Rotate(const Quat4& q, V3 v)
{
    V3 t = { 2 * (q.y * v.z - q.z * v.y), 2 * (q.z * v.x - q.x * v.z), 2 * (q.x * v.y - q.y * v.x) };
    return { v.x + q.w * t.x + (q.y * t.z - q.z * t.y),
             v.y + q.w * t.y + (q.z * t.x - q.x * t.z),
             v.z + q.w * t.z + (q.x * t.y - q.y * t.x) };
}

static void Apply(void* ped)
{
    uintptr_t clump = *(uintptr_t*)((uintptr_t)ped + 0x18);      // CEntity::m_pRwObject
    if (!clump) return;
    uintptr_t frame = *(uintptr_t*)(clump + 4);                  // RwObject::parent
    if (!frame) return;
    UpdateRwMatrix(GetMatrix(ped), (void*)(frame + 0x10));       // RwFrame::modelling
    UpdateRwFrame(ped);
}

static void Update()
{
    double now = Now();
    float dt = (float)(now - lastTime);
    lastTime = now;

    void* player = FindPlayerPed(-1);
    if (!player || !GetMatrix(player) || dt <= 0 || dt > 0.25f)
    {
        // Loading / pause lama: batalkan simulasi
        if (victim) { PhysStop(); victim = nullptr; }
        if (player && GetMatrix(player)) lastPlayer = GetMatrix(player)->pos;
        return;
    }
    if (dt > 1.0f / 20.0f) dt = 1.0f / 20.0f;

    V3 p = GetMatrix(player)->pos;
    V3 vel = { (p.x - lastPlayer.x) / dt, (p.y - lastPlayer.y) / dt, 0 };
    lastPlayer = p;

    if (victim)
    {
        if (GetPed(victimRef) != victim || !GetMatrix(victim)) { PhysStop(); victim = nullptr; return; }

        PhysStep(p, dt);
        V3 pos; Quat4 q; PhysGet(pos, q);
        Matrix* m = GetMatrix(victim);
        elapsed += dt;
        if (elapsed < 3.0f)
        {
            m->right = Rotate(q, original.right);
            m->fwd = Rotate(q, original.fwd);
            m->up = Rotate(q, original.up);
            m->pos = pos;
        }
        else // berdiri lagi di posisi akhir
        {
            m->right = original.right;
            m->fwd = original.fwd;
            m->up = original.up;
            m->pos = { pos.x, pos.y, original.pos.z };
            PhysStop();
            cooldown = 1.0f;
        }
        Apply(victim);
        if (elapsed >= 3.0f) victim = nullptr;
        return;
    }

    debugTimer += dt;
    bool debug = debugTimer >= 2.0f;
    if (debug) debugTimer = 0;
    float nearest = 999.0f;
    int count = 0;

    if (cooldown > 0) { cooldown -= dt; return; }
    float speed = sqrtf(vel.x * vel.x + vel.y * vel.y);
    if (debug) Log("jalan: speed=%.2f pool=%d", speed, *ppPedPool ? (*ppPedPool)->size : -1);
    if (speed > 15.0f || FindPlayerVehicle(-1, false)) return;

    Pool* pool = *ppPedPool;
    if (!pool) return;
    for (int i = 0; i < pool->size; ++i)
    {
        if (pool->flags[i] & 0x80) continue; // slot kosong
        int ref = (i << 8) | pool->flags[i];
        void* ped = GetPed(ref);
        if (!ped || ped == player || !GetMatrix(ped)) continue;

        V3 n = GetMatrix(ped)->pos;
        float dx = n.x - p.x, dy = n.y - p.y;
        float dist = sqrtf(dx * dx + dy * dy);
        ++count;
        if (dist < nearest) nearest = dist;
        if (speed < 0.6f || dist > 1.2f || fabsf(n.z - p.z) > 1.0f) continue;
        if (dx * vel.x + dy * vel.y <= 0) continue; // harus bergerak ke arah NPC

        victim = ped;
        victimRef = ref;
        original = *GetMatrix(ped);
        elapsed = 0;
        PhysStart(n, p, vel);
        Log("SENGGOL speed=%.2f jarak=%.2f", speed, dist);
        break;
    }
    if (debug) Log("ped=%d terdekat=%.2f", count, nearest);
}

DECL_HOOKv(GameProcess)
{
    GameProcess();
    Update();
}

ON_MOD_LOAD()
{
    logger->SetTag("JoltBump");
    remove(LOG_PATH);
    Log("JoltBump 0.3 dimuat");
    void* game = aml->GetLibHandle("libGTASA.so");
    if (!game) { logger->Error("libGTASA.so tidak ditemukan"); return; }

    SETSYM_TO(FindPlayerPed, game, "_Z13FindPlayerPedi");
    SETSYM_TO(FindPlayerVehicle, game, "_Z17FindPlayerVehicleib");
    SETSYM_TO(GetPed, game, "_ZN6CPools6GetPedEi");
    SETSYM_TO(UpdateRwMatrix, game, "_ZNK7CMatrix14UpdateRwMatrixEP11RwMatrixTag");
    SETSYM_TO(UpdateRwFrame, game, "_ZN7CEntity13UpdateRwFrameEv");
    SETSYM_TO(ppPedPool, game, "_ZN6CPools11ms_pPedPoolE");

    if (!FindPlayerPed || !FindPlayerVehicle || !GetPed || !UpdateRwMatrix || !UpdateRwFrame || !ppPedPool)
    {
        Log("Simbol hilang: %d %d %d %d %d %d", !FindPlayerPed, !FindPlayerVehicle, !GetPed, !UpdateRwMatrix, !UpdateRwFrame, !ppPedPool);
        return;
    }

    PhysInit();
    HOOKSYM(GameProcess, game, "_ZN5CGame7ProcessEv");
    Log("JoltBump siap");
}
