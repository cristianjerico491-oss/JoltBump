#include <mod/amlmod.h>
#include <mod/logger.h>
#include <stdint.h>
#include <time.h>
#include <math.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include "physics.h"

MYMOD(com.user.joltbump, JoltBump, 0.6, User)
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

#define CFG_PATH "/storage/emulated/0/Android_unprotected/data/com.rockstargames.gtasa/mods/JoltBump.ini"
struct Config { float aktif, jarak, minSpeed, dorong, kaku, sendi, terbaring, bangun, tembok, jatuh, reaksi; };
static Config cfg;

// Dibaca ulang tiap tabrakan, jadi bisa diubah tanpa restart game
static void LoadConfig()
{
    cfg = { 1, 1.1f, 1.0f, 0.7f, 1.0f, 0.7f, 5.0f, 1.0f, 1, 7.0f, 1.0f };
    struct { const char* key; float* v; float lo, hi; } keys[] = {
        { "aktif", &cfg.aktif, 0, 1 },
        { "jarak_senggol", &cfg.jarak, 0.6f, 2.0f },
        { "kecepatan_minimal", &cfg.minSpeed, 0.3f, 10 },
        { "kekuatan_dorong", &cfg.dorong, 0, 3 },
        { "kekakuan", &cfg.kaku, 0, 10 },
        { "kelenturan_sendi", &cfg.sendi, 0.1f, 1.5f },
        { "lama_terbaring", &cfg.terbaring, 1, 30 },
        { "waktu_bangun", &cfg.bangun, 0.1f, 5 },
        { "tembok", &cfg.tembok, 0, 1 },
        { "kecepatan_jatuh", &cfg.jatuh, 0, 20 },
        { "kekuatan_reaksi", &cfg.reaksi, 0, 2 },
    };
    FILE* f = fopen(CFG_PATH, "r");
    if (!f)
    {
        f = fopen(CFG_PATH, "w");
        if (!f) return;
        fputs("# Pengaturan JoltBump (berlaku di tabrakan berikutnya)\n", f);
        for (auto& k : keys) fprintf(f, "%s=%.2f\n", k.key, *k.v);
        fclose(f);
        return;
    }
    char line[128], key[64];
    float val;
    while (fgets(line, sizeof(line), f))
    {
        if (sscanf(line, " %63[a-z_] = %f", key, &val) != 2) continue;
        for (auto& k : keys)
            if (!strcmp(key, k.key) && val == val)
                *k.v = val < k.lo ? k.lo : val > k.hi ? k.hi : val;
    }
    fclose(f);
}

static bool (*LineOfSight)(const V3&, const V3&, void*, void**, bool, bool, bool, bool, bool, bool, bool, bool);

// Sinar ke dunia game (hanya bangunan dan objek)
static bool Ray(V3 a, V3 b, V3* hit, V3* normal)
{
    alignas(8) unsigned char col[128] = {}; // CColPoint: posisi 0x00, normal 0x10
    void* ent = nullptr;
    if (!LineOfSight(a, b, col, &ent, true, false, false, true, false, false, false, false)) return false;
    if (hit) *hit = *(V3*)col;
    if (normal) *normal = *(V3*)(col + 0x10);
    return true;
}

static float GroundZ(float x, float y, float fromZ, float fallback)
{
    V3 hit;
    return Ray({ x, y, fromZ }, { x, y, fromZ - 8.0f }, &hit, nullptr) ? hit.z : fallback;
}

static World world;
static void ScanWorld(V3 c) // c = posisi NPC
{
    world.x0 = c.x - GRID_STEP * (GRID - 1) / 2;
    world.y0 = c.y - GRID_STEP * (GRID - 1) / 2;
    for (int y = 0; y < GRID; ++y)
        for (int x = 0; x < GRID; ++x)
            world.z[y * GRID + x] = GroundZ(world.x0 + x * GRID_STEP, world.y0 + y * GRID_STEP,
                                            c.z + 0.3f, c.z - 1.0f);
    world.wallCount = 0;
    if (cfg.tembok < 0.5f) return;
    for (int i = 0; i < 16; ++i)
    {
        float a = i * 6.2831853f / 16;
        V3 end = { c.x + cosf(a) * 3.5f, c.y + sinf(a) * 3.5f, c.z - 0.3f };
        V3 hit, n;
        if (Ray({ c.x, c.y, c.z - 0.3f }, end, &hit, &n) && fabsf(n.z) < 0.5f)
            world.walls[world.wallCount++] = { hit, n };
    }
}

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
static float blend, standZ;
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

// Reaksi senggol bahu: NPC tetap berdiri, hanya badan atas yang terdorong
static constexpr float FLINCH_TIME = 0.9f;
static void* flinchPed;
static int flinchRef;
static float flinchT, twist, lean;
static V3 leanAxis;
static bool hitLeft;

static V3 Rotate(V3 v, V3 k, float a) // Rodrigues, k = sumbu satuan
{
    float c = cosf(a), s = sinf(a), d = (k.x * v.x + k.y * v.y + k.z * v.z) * (1 - c);
    return { v.x * c + (k.y * v.z - k.z * v.y) * s + k.x * d,
             v.y * c + (k.z * v.x - k.x * v.z) * s + k.y * d,
             v.z * c + (k.x * v.y - k.y * v.x) * s + k.z * d };
}

static void RotateBone(Matrix& b, V3 pivot, V3 axis, float a)
{
    V3 r = Rotate({ b.pos.x - pivot.x, b.pos.y - pivot.y, b.pos.z - pivot.z }, axis, a);
    b.pos = { pivot.x + r.x, pivot.y + r.y, pivot.z + r.z };
    b.right = Rotate(b.right, axis, a);
    b.fwd = Rotate(b.fwd, axis, a);
    b.up = Rotate(b.up, axis, a);
}

static void StartFlinch(void* ped, int ref, V3 player, V3 vel, float speed)
{
    Matrix* m = GetMatrix(ped);
    float rx = player.x - m->pos.x, ry = player.y - m->pos.y; // arah titik kena
    hitLeft = rx * m->right.x + ry * m->right.y < 0;

    float power = (0.5f + speed / 8.0f) * cfg.reaksi;
    if (power > 1.6f) power = 1.6f;
    // momen putar: sisi yang kena ikut terdorong searah gerak CJ
    float torque = (rx * vel.y - ry * vel.x) / (speed + 0.001f);
    float side = fabsf(torque) > 0.1f ? (torque > 0 ? 1.0f : -1.0f) : (hitLeft ? -1.0f : 1.0f);
    twist = side * 0.65f * power;
    lean = 0.30f * power;
    leanAxis = { -vel.y / (speed + 0.001f), vel.x / (speed + 0.001f), 0 };

    flinchPed = ped;
    flinchRef = ref;
    flinchT = 0;
    Log("BAHU %s speed=%.2f", hitLeft ? "kiri" : "kanan", speed);
}

static void ApplyFlinch(Hierarchy* h)
{
    // naik cepat lalu kembali pelan sambil sedikit mengayun
    float t = flinchT;
    float k = 1.8f * sinf(t * 9.0f) * expf(-4.0f * t);
    if (t > FLINCH_TIME - 0.2f) k *= (FLINCH_TIME - t) / 0.2f;

    V3 spine = {}, shoulder = {};
    bool hasSpine = false, hasShoulder = false;
    for (int i = 0; i < h->numNodes; ++i)
    {
        if (h->nodes[i].id == 3) { spine = h->matrices[i].pos; hasSpine = true; }
        if (h->nodes[i].id == (hitLeft ? 32 : 22)) { shoulder = h->matrices[i].pos; hasShoulder = true; }
    }
    if (!hasSpine || !hasShoulder) return;

    for (int i = 0; i < h->numNodes; ++i)
    {
        int id = h->nodes[i].id;
        Matrix& b = h->matrices[i];
        bool arm = hitLeft ? (id >= 32 && id <= 36) : (id >= 22 && id <= 26);
        bool upper = (id >= 3 && id <= 8) || (id >= 21 && id <= 36) ||
                     id == 201 || id == 301 || id == 302;
        if (!upper) continue;
        if (arm) RotateBone(b, shoulder, leanAxis, -0.6f * fabsf(twist) * k); // lengan terayun
        RotateBone(b, spine, { 0, 0, 1 }, twist * k);
        RotateBone(b, spine, leanAxis, lean * k);
    }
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
        flinchPed = nullptr;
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
        elapsed += dt;
        blend = elapsed <= cfg.terbaring ? 0.0f : (elapsed - cfg.terbaring) / cfg.bangun;
        if (blend > 1.0f) blend = 1.0f;

        Matrix* m = GetMatrix(victim);
        V3 root = PhysRoot();
        if (elapsed <= cfg.terbaring)
            standZ = GroundZ(root.x, root.y, root.z + 0.5f, standZ - 1.0f) + 1.0f;
        m->pos = { root.x, root.y, standZ }; // AI tidak bisa jalan pergi
        Apply(victim);
        if (blend >= 1.0f) // sudah berdiri
        {
            Log("selesai, pose ditulis %d kali", posed);
            PhysStop();
            victim = nullptr;
            cooldown = 1.0f;
        }
        return;
    }

    if (flinchPed)
    {
        flinchT += dt;
        if (flinchT >= FLINCH_TIME || GetPed(flinchRef) != flinchPed)
        {
            flinchPed = nullptr;
            cooldown = 0.3f;
        }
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
        if (cfg.aktif < 0.5f || speed < cfg.minSpeed || dist > cfg.jarak || fabsf(n.z - p.z) > 1.0f) continue;
        if (dx * vel.x + dy * vel.y <= 0) continue; // harus bergerak ke arah NPC

        Hierarchy* h = HierarchyOf(ped);
        if (!h) { Log("NPC tanpa data tulang"); continue; }
        if (flinchPed && speed < cfg.jatuh) break; // reaksi masih berjalan
        LoadConfig();
        if (speed < cfg.jatuh) // senggolan: cukup reaksi bahu
        {
            if (!flinchPed) StartFlinch(ped, ref, p, vel, speed);
            break;
        }
        flinchPed = nullptr;
        int ids[64];
        for (int b = 0; b < h->numNodes; ++b) ids[b] = h->nodes[b].id;
        ScanWorld(n);
        Tune tune = { cfg.kaku, cfg.sendi, cfg.dorong };
        if (!PhysStart(h->matrices, ids, h->numNodes, world, p, vel, tune))
        {
            Log("ragdoll gagal dibuat, tulang=%d", h->numNodes);
            continue;
        }

        victim = ped;
        victimRef = ref;
        posed = 0;
        blend = 0;
        standZ = n.z;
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
    if (flinchPed && entity == flinchPed)
    {
        Hierarchy* fh = HierarchyOf(entity);
        if (fh) ApplyFlinch(fh);
        return;
    }
    if (!victim || entity != victim) return;
    Hierarchy* h = HierarchyOf(entity);
    if (!h) return;
    for (int i = 0; i < h->numNodes; ++i) PhysBone(i, h->matrices[i], blend);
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
    Log("JoltBump 0.6 dimuat");
    void* game = aml->GetLibHandle("libGTASA.so");
    if (!game) { logger->Error("libGTASA.so tidak ditemukan"); return; }

    SETSYM_TO(FindPlayerPed, game, "_Z13FindPlayerPedi");
    SETSYM_TO(FindPlayerVehicle, game, "_Z17FindPlayerVehicleib");
    SETSYM_TO(GetPed, game, "_ZN6CPools6GetPedEi");
    SETSYM_TO(UpdateRwMatrix, game, "_ZNK7CMatrix14UpdateRwMatrixEP11RwMatrixTag");
    SETSYM_TO(UpdateRwFrame, game, "_ZN7CEntity13UpdateRwFrameEv");
    SETSYM_TO(GetHierarchy, game, "_Z29GetAnimHierarchyFromSkinClumpP7RpClump");
    SETSYM_TO(FrameHierarchy, game, "_Z24RpHAnimFrameGetHierarchyP7RwFrame");
    SETSYM_TO(LineOfSight, game, "_ZN6CWorld18ProcessLineOfSightERK7CVectorS2_R9CColPointRP7CEntitybbbbbbbb");
    SETSYM_TO(ppPedPool, game, "_ZN6CPools11ms_pPedPoolE");

    if (!FindPlayerPed || !FindPlayerVehicle || !GetPed || !UpdateRwMatrix || !UpdateRwFrame || !ppPedPool || !LineOfSight || (!GetHierarchy && !FrameHierarchy))
    {
        Log("Simbol hilang: %d %d %d %d %d %d", !FindPlayerPed, !FindPlayerVehicle, !GetPed, !UpdateRwMatrix, !UpdateRwFrame, !ppPedPool);
        Log("LineOfSight hilang: %d", !LineOfSight);
        Log("Hierarchy hilang: %d %d", !GetHierarchy, !FrameHierarchy);
        return;
    }

    Log("cara hierarchy: %s", GetHierarchy ? "clump" : "frame");
    PhysInit();
    LoadConfig();
    HOOKSYM(UpdateRpHAnim, game, "_ZN7CEntity13UpdateRpHAnimEv");
    HOOKSYM(GameProcess, game, "_ZN5CGame7ProcessEv");
    Log("JoltBump siap");
}
