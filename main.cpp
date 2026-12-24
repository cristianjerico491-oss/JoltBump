#include <mod/amlmod.h>
#include <mod/logger.h>
#include <stdint.h>
#include <time.h>
#include <math.h>
#include <stdio.h>
#include <stdarg.h>
#include "physics.h"

MYMOD(com.user.joltbump, JoltBump, 0.4, User)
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
static void* (*GetHierarchy)(void*);      // cara 1: dari clump
static void* (*FrameHierarchy)(void*);    // cadangan: telusuri frame
struct HNode { int id, index, flags; void* frame; };
struct Hierarchy { int flags, numNodes; Matrix* matrices; void* unaligned; HNode* nodes; };
static void (*UpdateRwFrame)(void*);

struct Pool { uint8_t* objects; uint8_t* flags; int size; };
static Pool** ppPedPool;

static Matrix* GetMatrix(void* ent) { return *(Matrix**)((uintptr_t)ent + 0x14); } // offset 32-bit

static void* victim = nullptr;
static int victimRef;
static Matrix original;
static float elapsed, cooldown;
static int posed;
static V3 lastPlayer;
static double lastTime;

static double Now()
{
    timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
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

static void* SearchFrame(uintptr_t frame, int depth)
{
    for (; frame && depth < 8; frame = *(uintptr_t*)(frame + 0x9C)) // RwFrame::next
    {
        void* h = FrameHierarchy((void*)frame);
        if (!h) h = SearchFrame(*(uintptr_t*)(frame + 0x98), depth + 1); // RwFrame::child
        if (h) return h;
    }
    return nullptr;
}

static Hierarchy* HierarchyOf(void* ped)
{
    void* clump = *(void**)((uintptr_t)ped + 0x18);
    if (!clump) return nullptr;
    Hierarchy* h = nullptr;
    if (GetHierarchy) h = (Hierarchy*)GetHierarchy(clump);
    else
    {
        uintptr_t frame = *(uintptr_t*)((uintptr_t)clump + 4);
        if (frame) h = (Hierarchy*)SearchFrame(frame, 0);
    }
    if (!h || !h->matrices || !h->nodes || h->numNodes < 20 || h->numNodes > 64) return nullptr;
    return h;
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
        Matrix* m = GetMatrix(victim);
        V3 root = PhysRoot();
        m->pos = { root.x, root.y, original.pos.z }; // AI tidak bisa jalan pergi
        elapsed += dt;
        Apply(victim);
        if (elapsed >= 4.0f) // berdiri lagi
        {
            Log("selesai, pose ditulis %d kali", posed);
            PhysStop();
            victim = nullptr;
            cooldown = 1.0f;
        }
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

        Hierarchy* h = HierarchyOf(ped);
        if (!h) { Log("NPC tanpa data tulang"); continue; }
        int ids[64];
        for (int b = 0; b < h->numNodes; ++b) ids[b] = h->nodes[b].id;
        if (!PhysStart(h->matrices, ids, h->numNodes, n.z - 1.0f, p, vel))
        {
            Log("ragdoll gagal dibuat, tulang=%d", h->numNodes);
            continue;
        }

        victim = ped;
        victimRef = ref;
        posed = 0;
        original = *GetMatrix(ped);
        elapsed = 0;
        Log("SENGGOL speed=%.2f jarak=%.2f", speed, dist);
        break;
    }
    if (debug) Log("ped=%d terdekat=%.2f", count, nearest);
}

// Dipanggil setelah animasi: timpa matriks tulang dengan hasil fisika
DECL_HOOKv(UpdateRpHAnim, void* entity)
{
    UpdateRpHAnim(entity);
    if (!victim || entity != victim) return;
    Hierarchy* h = HierarchyOf(entity);
    if (!h) return;
    for (int i = 0; i < h->numNodes; ++i) PhysBone(i, h->matrices[i]);
    ++posed;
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
    Log("JoltBump 0.4 dimuat");
    void* game = aml->GetLibHandle("libGTASA.so");
    if (!game) { logger->Error("libGTASA.so tidak ditemukan"); return; }

    SETSYM_TO(FindPlayerPed, game, "_Z13FindPlayerPedi");
    SETSYM_TO(FindPlayerVehicle, game, "_Z17FindPlayerVehicleib");
    SETSYM_TO(GetPed, game, "_ZN6CPools6GetPedEi");
    SETSYM_TO(UpdateRwMatrix, game, "_ZNK7CMatrix14UpdateRwMatrixEP11RwMatrixTag");
    SETSYM_TO(UpdateRwFrame, game, "_ZN7CEntity13UpdateRwFrameEv");
    SETSYM_TO(GetHierarchy, game, "_Z29GetAnimHierarchyFromSkinClumpP7RpClump");
    SETSYM_TO(FrameHierarchy, game, "_Z24RpHAnimFrameGetHierarchyP7RwFrame");
    SETSYM_TO(ppPedPool, game, "_ZN6CPools11ms_pPedPoolE");

    if (!FindPlayerPed || !FindPlayerVehicle || !GetPed || !UpdateRwMatrix || !UpdateRwFrame || !ppPedPool || (!GetHierarchy && !FrameHierarchy))
    {
        Log("Simbol hilang: %d %d %d %d %d %d", !FindPlayerPed, !FindPlayerVehicle, !GetPed, !UpdateRwMatrix, !UpdateRwFrame, !ppPedPool);
        Log("Hierarchy hilang: %d %d", !GetHierarchy, !FrameHierarchy);
        return;
    }

    Log("cara hierarchy: %s", GetHierarchy ? "clump" : "frame");
    PhysInit();
    HOOKSYM(UpdateRpHAnim, game, "_ZN7CEntity13UpdateRpHAnimEv");
    HOOKSYM(GameProcess, game, "_ZN5CGame7ProcessEv");
    Log("JoltBump siap");
}
