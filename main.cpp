#include <mod/amlmod.h>
#include <mod/logger.h>
#include <stdint.h>
#include <time.h>
#include <math.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include "physics.h"

MYMOD(com.user.joltbump, JoltBump, 1.0, User)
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
struct Config { float aktif, jarak, minSpeed, dorong, kaku, sendi, terbaring, bangun, tembok, jatuh, reaksi, peluru, pegang; };
static Config cfg;

// Dibaca ulang tiap tabrakan, jadi bisa diubah tanpa restart game
static void LoadConfig()
{
    cfg = { 1, 1.1f, 1.0f, 0.7f, 1.0f, 0.7f, 5.0f, 1.0f, 1, 7.0f, 1.0f, 3, 3.0f };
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
        { "peluru_sampai_jatuh", &cfg.peluru, 1, 20 },
        { "lama_pegang_luka", &cfg.pegang, 0.5f, 10 },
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
                                            c.z + 1.0f, c.z - 1.0f);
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
static Pool** ppVehiclePool;
static void* (*GetVehicle)(int);
static bool (*IsAlive)(const void*);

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
static constexpr float FLINCH_TIME = 1.2f;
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

// Putar tulang first..last terhadap titik tulang "at"
static void Bend(Hierarchy* h, int at, int first, int last, V3 axis, float angle)
{
    V3 pivot = {}; bool ok = false;
    for (int i = 0; i < h->numNodes; ++i)
        if (h->nodes[i].id == at) { pivot = h->matrices[i].pos; ok = true; }
    if (!ok) return;
    for (int i = 0; i < h->numNodes; ++i)
        if (h->nodes[i].id >= first && h->nodes[i].id <= last)
            RotateBone(h->matrices[i], pivot, axis, angle);
}

// Terhuyung: dada membusung, kepala terdongak, lengan terlempar ke belakang, satu kaki melangkah
static void ApplyFlinch(void* ped, Hierarchy* h)
{
    float t = flinchT;
    float k = t < 0.18f ? t / 0.18f : t < 0.5f ? 1.0f : (FLINCH_TIME - t) / (FLINCH_TIME - 0.5f);
    if (k <= 0) return;
    k = k * k * (3 - 2 * k); // halus

    V3 f = GetMatrix(ped)->fwd;
    V3 side = { -f.y, f.x, 0 };   // + = membungkuk / lengan ke belakang
    V3 front = { f.x, f.y, 0 };   // sumbu membuka lengan ke samping
    V3 up = { 0, 0, 1 };
    float p = fabsf(twist) / 0.65f; // kekuatan benturan
    if (p > 1.3f) p = 1.3f;

    // lengan (sisi yang kena terlempar lebih jauh)
    float l = (hitLeft ? 1.3f : 0.9f) * p * k, r = (hitLeft ? 0.9f : 1.3f) * p * k;
    Bend(h, 32, 32, 36, side, l);
    Bend(h, 32, 32, 36, front, 0.6f * p * k);
    Bend(h, 33, 33, 36, side, -0.5f * p * k);
    Bend(h, 22, 22, 26, side, r);
    Bend(h, 22, 22, 26, front, -0.6f * p * k);
    Bend(h, 23, 23, 26, side, -0.5f * p * k);

    Bend(h, 5, 5, 8, side, -0.45f * p * k); // kepala terdongak

    // badan melengkung ke belakang dan terpelintir
    static const int ranges[][2] = { { 3, 8 }, { 21, 36 }, { 201, 201 }, { 301, 302 } };
    for (auto& g : ranges)
    {
        Bend(h, 3, g[0], g[1], side, -0.35f * p * k);
        Bend(h, 3, g[0], g[1], up, twist * 0.8f * k);
    }

    // kaki sisi seberang terangkat melangkah
    int hip = hitLeft ? 51 : 41;
    Bend(h, hip, hip, hip + 3, side, -0.7f * p * k);
    Bend(h, hip + 1, hip + 1, hip + 3, side, 0.9f * p * k);
}

static void (*BlendAnimation)(void*, int, int, float);
static bool rising;
static V3 getPos, getFwd, getRight;

// Putar NPC searah badannya, lalu mainkan animasi bangun bawaan game
static void StartGetUp(void* ped)
{
    rising = true;
    V3 root = PhysRoot();
    getPos = { root.x, root.y, standZ };
    getFwd = GetMatrix(ped)->fwd;
    getRight = GetMatrix(ped)->right;

    Hierarchy* h = HierarchyOf(ped);
    void* clump = *(void**)((uintptr_t)ped + 0x18);
    if (!h || !clump) return;
    V3 pelvis = {}, head = {}, ls = {}, rs = {};
    int found = 0;
    for (int i = 0; i < h->numNodes; ++i)
    {
        Matrix b = h->matrices[i];
        PhysBone(i, b, 0); // posisi tulang menurut ragdoll
        switch (h->nodes[i].id)
        {
            case 2:  pelvis = b.pos; found |= 1; break;
            case 6:  head = b.pos;   found |= 2; break;
            case 32: ls = b.pos;     found |= 4; break;
            case 22: rs = b.pos;     found |= 8; break;
        }
    }
    if (found != 15) return;
    float hx = head.x - pelvis.x, hy = head.y - pelvis.y;
    float sx = rs.x - ls.x, sy = rs.y - ls.y;
    float frontZ = hx * sy - hy * sx; // arah dada: negatif = tengkurap
    bool faceDown = frontZ < 0;
    float len = sqrtf(hx * hx + hy * hy);
    if (len > 0.15f)
    {
        float s = (faceDown ? 1.0f : -1.0f) / len;
        getFwd = { hx * s, hy * s, 0 };
        getRight = { getFwd.y, -getFwd.x, 0 };
    }
    BlendAnimation(clump, 0, faceDown ? 115 : 112, 8.0f); // GET_UP_FRONT / GET_UP
    Log("bangun: %s", faceDown ? "tengkurap" : "telentang");
}

static bool Dead(void* ped) { return IsAlive && !IsAlive(ped); }

// NPC di dalam/di atas kendaraan (atau menempel dengannya) dibiarkan ke game
static bool NearVehicle(void* ped)
{
    if (!ppVehiclePool || !*ppVehiclePool || !GetVehicle) return false;
    V3 p = GetMatrix(ped)->pos;
    Pool* pool = *ppVehiclePool;
    for (int i = 0; i < pool->size; ++i)
    {
        if (pool->flags[i] & 0x80) continue;
        void* v = GetVehicle((i << 8) | pool->flags[i]);
        if (!v || !GetMatrix(v)) continue;
        V3 q = GetMatrix(v)->pos;
        float x = q.x - p.x, y = q.y - p.y;
        if (x * x + y * y < 1.3f * 1.3f && fabsf(q.z - p.z) < 1.5f) return true;
    }
    return false;
}

// Pose mayat yang sudah diam disimpan, sehingga ragdoll bisa dipakai NPC lain
struct Corpse { void* ped; int ref, count; Matrix bones[64]; };
static Corpse corpses[12];
static int nextCorpse;

static bool IsCorpse(void* ped)
{
    for (const Corpse& c : corpses) if (c.ped == ped) return true;
    return false;
}

static void FreezeCorpse(void* ped, int ref)
{
    Hierarchy* h = HierarchyOf(ped);
    if (!h) return;
    Corpse& c = corpses[nextCorpse];
    nextCorpse = (nextCorpse + 1) % 12;
    c.ped = ped; c.ref = ref; c.count = h->numNodes;
    for (int i = 0; i < c.count; ++i) { c.bones[i] = h->matrices[i]; PhysBone(i, c.bones[i], 0); }
}

static bool StartRagdoll(void* ped, int ref, V3 player, V3 vel)
{
    Hierarchy* h = HierarchyOf(ped);
    if (!h) return false;
    int ids[64];
    for (int i = 0; i < h->numNodes; ++i) ids[i] = h->nodes[i].id;
    V3 n = GetMatrix(ped)->pos;
    ScanWorld(n);
    Tune tune = { cfg.kaku, cfg.sendi, cfg.dorong };
    if (!PhysStart(h->matrices, ids, h->numNodes, world, player, vel, tune))
    {
        Log("ragdoll gagal dibuat, tulang=%d", h->numNodes);
        return false;
    }
    victim = ped;
    victimRef = ref;
    posed = 0;
    blend = 0;
    standZ = n.z;
    original = *GetMatrix(ped);
    elapsed = 0;
    rising = false;
    return true;
}

// ---------- Tembakan: pegang luka, lalu jatuh ----------
struct Wound { void* ped; int ref, hits, piece; float t, since; bool fall; V3 dir; };
static Wound wounds[8];

static int RefOf(void* ped)
{
    Pool* pool = *ppPedPool;
    if (!pool) return -1;
    for (int i = 0; i < pool->size; ++i)
    {
        if (pool->flags[i] & 0x80) continue;
        int ref = (i << 8) | pool->flags[i];
        if (GetPed(ref) == ped) return ref;
    }
    return -1;
}

static void OnShot(void* ped, void* attacker, int piece)
{
    if (!ped || !GetMatrix(ped) || ped == FindPlayerPed(-1) || ped == victim) return;
    if (IsCorpse(ped) || NearVehicle(ped))
    {
        // sudah jadi mayat ragdoll, atau berkendara
        for (Wound& s : wounds) if (s.ped == ped) s.ped = nullptr;
        return;
    }
    Wound* w = nullptr;
    for (Wound& s : wounds) if (s.ped == ped) w = &s;
    if (!w)
    {
        int ref = RefOf(ped);
        if (ref < 0) return;
        for (Wound& s : wounds) if (!s.ped) { w = &s; break; }
        if (!w) w = &wounds[0];
        *w = { ped, ref, 0, piece, 0, 0, false, {} };
        LoadConfig();
    }
    if (w->hits > 0 && w->since < 0.05f) return; // peluru yang sama / shotgun
    if (piece != w->piece) w->t = 0;
    else if (w->t > 0.2f) w->t = 0.2f;           // tangan tetap di luka
    w->piece = piece;
    w->since = 0;
    ++w->hits;

    V3 n = GetMatrix(ped)->pos;
    V3 d = { 0, 0, 0 };
    if (attacker && GetMatrix(attacker))
    {
        V3 a = GetMatrix(attacker)->pos;
        float x = n.x - a.x, y = n.y - a.y, len = sqrtf(x * x + y * y) + 0.001f;
        d = { x / len * 3.0f, y / len * 3.0f, 0 };
    }
    w->dir = d;
    if (w->hits >= (int)cfg.peluru) w->fall = true;
    Log("TEMBAK bagian=%d ke-%d", piece, w->hits);
}

static void UpdateWounds(void* player, float dt)
{
    for (Wound& w : wounds)
    {
        if (!w.ped) continue;
        w.t += dt;
        w.since += dt;
        if (GetPed(w.ref) != w.ped || !GetMatrix(w.ped) || w.since > 8.0f || NearVehicle(w.ped)) { w.ped = nullptr; continue; }
        if (Dead(w.ped)) w.fall = true; // mati: ambruk sebagai ragdoll
        if (w.fall && !victim)
        {
            if (flinchPed == w.ped) flinchPed = nullptr;
            if (StartRagdoll(w.ped, w.ref, GetMatrix(player)->pos, w.dir)) Log(Dead(w.ped) ? "MATI ragdoll (%d peluru)" : "JATUH setelah %d peluru", w.hits);
            w.ped = nullptr;
        }
    }
}

static V3 Sub(V3 a, V3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
static V3 Add(V3 a, V3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
static V3 Mul(V3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
static float Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static V3 Cross(V3 a, V3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
static V3 Norm(V3 a) { float l = sqrtf(Dot(a, a)); return l > 1e-5f ? Mul(a, 1 / l) : V3{ 0, 0, 1 }; }

static int Find(Hierarchy* h, int id)
{
    for (int i = 0; i < h->numNodes; ++i) if (h->nodes[i].id == id) return i;
    return -1;
}

// Putar tulang first..last supaya arah (from) menjadi arah (to), sebesar bobot w
static void Swing(Hierarchy* h, int first, int last, V3 pivot, V3 from, V3 to, float w)
{
    V3 a = Norm(from), b = Norm(to), axis = Cross(a, b);
    float s = sqrtf(Dot(axis, axis));
    if (s < 1e-4f) return;
    float angle = atan2f(s, Dot(a, b)) * w;
    axis = Mul(axis, 1 / s);
    for (int i = 0; i < h->numNodes; ++i)
        if (h->nodes[i].id >= first && h->nodes[i].id <= last)
            RotateBone(h->matrices[i], pivot, axis, angle);
}

// IK dua tulang: tangan diarahkan ke titik target
static void Reach(Hierarchy* h, bool left, V3 target, V3 fwd, V3 out, float w)
{
    int upper = left ? 32 : 22, last = left ? 36 : 26;
    int is = Find(h, upper), ie = Find(h, upper + 1), ih = Find(h, upper + 3);
    if (is < 0 || ie < 0 || ih < 0) return;
    V3 S = h->matrices[is].pos, E = h->matrices[ie].pos, H = h->matrices[ih].pos;
    float l1 = sqrtf(Dot(Sub(E, S), Sub(E, S))), l2 = sqrtf(Dot(Sub(H, E), Sub(H, E)));
    V3 to = Sub(target, S);
    float d = sqrtf(Dot(to, to));
    float lo = fabsf(l1 - l2) + 0.02f, hi = l1 + l2 - 0.01f;
    d = d < lo ? lo : d > hi ? hi : d;
    V3 dir = Norm(to);
    float x = (l1 * l1 - l2 * l2 + d * d) / (2 * d);
    float y = sqrtf(fmaxf(l1 * l1 - x * x, 0));
    V3 pole = { out.x + fwd.x * 0.3f, out.y + fwd.y * 0.3f, -0.6f }; // siku keluar-bawah
    pole = Norm(Sub(pole, Mul(dir, Dot(pole, dir))));
    V3 newE = Add(S, Add(Mul(dir, x), Mul(pole, y)));
    V3 newH = Add(S, Mul(dir, d));

    Swing(h, upper, last, S, Sub(E, S), Sub(newE, S), w);
    E = h->matrices[ie].pos;
    H = h->matrices[ih].pos;
    Swing(h, upper + 1, last, E, Sub(H, E), Sub(newH, E), w);
}

static void ApplyWound(void* ped, Hierarchy* h, const Wound& w)
{
    float k = w.t / 0.18f;
    if (k > 1) k = 1;
    float end = (cfg.pegang - w.t) / 0.4f;
    if (end < k) k = end;
    if (k <= 0) return;

    Matrix* m = GetMatrix(ped);
    V3 fwd = Norm(m->fwd), right = Norm(m->right);
    bool leftSide = w.piece == 5 || w.piece == 7;
    bool leg = w.piece == 7 || w.piece == 8 || w.piece == 0;

    int spine = Find(h, 3);
    if (spine < 0) return;
    // membungkuk menahan sakit (lebih dalam kalau kaki yang kena)
    V3 pivot = h->matrices[spine].pos;
    float bend = (leg ? 0.7f : (w.piece == 9 || w.piece == 2) ? 0.15f : 0.3f) * k;
    V3 up = { 0, 0, 1 };
    V3 axis = Norm(Cross(up, fwd));
    for (int i = 0; i < h->numNodes; ++i)
    {
        int id = h->nodes[i].id;
        if ((id >= 3 && id <= 8) || (id >= 21 && id <= 36) || id == 201 || id == 301 || id == 302)
            RotateBone(h->matrices[i], pivot, axis, bend);
    }

    int a, b;
    switch (w.piece)
    {
        case 9: case 2: a = 6;  b = 7;  break; // kepala
        case 5:         a = 32; b = 33; break; // lengan kiri
        case 6:         a = 22; b = 23; break; // lengan kanan
        case 7:         a = 41; b = 42; break; // paha kiri
        case 8: case 0: a = 51; b = 52; break; // paha kanan
        case 4: case 1: a = 2;  b = 3;  break; // perut
        default:        a = 3;  b = 4;  break; // dada
    }
    int ia = Find(h, a), ib = Find(h, b);
    if (ia < 0 || ib < 0) return;
    V3 target = Mul(Add(h->matrices[ia].pos, h->matrices[ib].pos), 0.5f);
    float depth = leg ? 0.08f : 0.13f;
    target = Add(target, Mul(fwd, depth));

    bool head = w.piece == 9 || w.piece == 2;
    bool body = w.piece == 3 || w.piece == 4 || w.piece == 1;
    // lengan yang kena dipegang tangan seberang; kaki dipegang tangan sesisi
    bool useLeft = leg ? leftSide : (w.piece == 6);
    if (head || body)
    {
        Reach(h, true, Sub(target, Mul(right, 0.07f)), fwd, Mul(right, -1), k);
        Reach(h, false, Add(target, Mul(right, 0.07f)), fwd, right, k);
    }
    else
        Reach(h, useLeft, target, fwd, useLeft ? Mul(right, -1) : right, k);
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
        for (Wound& w : wounds) w.ped = nullptr;
        if (player && GetMatrix(player)) lastPlayer = GetMatrix(player)->pos;
        return;
    }
    if (dt > 1.0f / 20.0f) dt = 1.0f / 20.0f;

    V3 p = GetMatrix(player)->pos;
    V3 vel = { (p.x - lastPlayer.x) / dt, (p.y - lastPlayer.y) / dt, 0 };
    lastPlayer = p;

    if (victim)
    {
        for (Wound& w : wounds) if (w.ped) { w.t += dt; w.since += dt; if (GetPed(w.ref) != w.ped) w.ped = nullptr; }

        if (GetPed(victimRef) != victim || !GetMatrix(victim)) { PhysStop(); victim = nullptr; return; }

        PhysStep(p, dt);
        elapsed += dt;
        bool dead = Dead(victim);
        if (!dead && !rising && elapsed >= cfg.terbaring) StartGetUp(victim);
        blend = rising ? (elapsed - cfg.terbaring) / cfg.bangun : 0.0f;
        if (blend > 1.0f) blend = 1.0f;

        Matrix* m = GetMatrix(victim);
        V3 root = PhysRoot();
        if (elapsed <= cfg.terbaring)
            standZ = PhysGround(root.x, root.y) + 1.0f;
        if (!rising) m->pos = { root.x, root.y, standZ }; // AI tidak bisa jalan pergi
        else
        {
            m->right = getRight; m->fwd = getFwd; m->up = { 0, 0, 1 };
            m->pos = getPos;
        }
        Apply(victim);
        if ((rising && elapsed >= cfg.terbaring + 1.8f) || (dead && elapsed >= 5.0f))
        {
            Log("selesai, pose ditulis %d kali", posed);
            if (dead && !rising) FreezeCorpse(victim, victimRef);
            PhysStop();
            victim = nullptr;
            cooldown = 1.0f;
        }
        return;
    }

    for (Corpse& c : corpses) if (c.ped && GetPed(c.ref) != c.ped) c.ped = nullptr; // mayat sudah hilang
    UpdateWounds(player, dt);
    if (victim) return;

    if (flinchPed)
    {
        flinchT += dt;
        if (GetPed(flinchRef) == flinchPed && GetMatrix(flinchPed) && flinchT < 0.6f)
        {
            float push = 1.6f * (1 - flinchT / 0.6f) * dt; // terdorong sekitar setengah meter
            Matrix* fm = GetMatrix(flinchPed);
            fm->pos.x += leanAxis.y * push;
            fm->pos.y -= leanAxis.x * push;
            Apply(flinchPed);
        }
        if (flinchT >= FLINCH_TIME || GetPed(flinchRef) != flinchPed || Dead(flinchPed))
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

        if (Dead(ped) || NearVehicle(ped)) continue;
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
        if (!StartRagdoll(ped, ref, p, vel)) continue;
        Log("SENGGOL speed=%.2f jarak=%.2f", speed, dist);
        break;
    }
    if (debug) Log("ped=%d terdekat=%.2f", count, nearest);
}

// Dipanggil setelah animasi: timpa matriks tulang dengan hasil fisika
DECL_HOOKv(UpdateRpHAnim, void* entity)
{
    UpdateRpHAnim(entity);
    for (const Corpse& c : corpses)
        if (c.ped == entity && GetPed(c.ref) == entity)
        {
            Hierarchy* ch = HierarchyOf(entity);
            if (ch && ch->numNodes == c.count)
                for (int i = 0; i < c.count; ++i) ch->matrices[i] = c.bones[i];
            return;
        }
    for (const Wound& w : wounds)
        if (w.ped == entity && entity != victim && !Dead(entity))
        {
            Hierarchy* wh = HierarchyOf(entity);
            if (wh) ApplyWound(entity, wh, w);
            return;
        }
    if (flinchPed && entity == flinchPed)
    {
        Hierarchy* fh = HierarchyOf(entity);
        if (fh) ApplyFlinch(entity, fh);
        return;
    }
    if (!victim || entity != victim) return;
    Hierarchy* h = HierarchyOf(entity);
    if (!h) return;
    for (int i = 0; i < h->numNodes; ++i) PhysBone(i, h->matrices[i], blend);
    ++posed;
}

// Dipanggil game saat peluru mengenai ped (sudah tahu bagian tubuhnya)
DECL_HOOK(uint8_t, DamageEvent, void* victimPed, void* attacker, int weapon, int damage, int piece, int direction)
{
    uint8_t result = DamageEvent(victimPed, attacker, weapon, damage, piece, direction);
    bool gun = (weapon >= 22 && weapon <= 34) || weapon == 38;
    if (gun && cfg.aktif >= 0.5f) OnShot(victimPed, attacker, piece);
    return result;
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
    Log("JoltBump 1.0 dimuat");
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
    SETSYM_TO(BlendAnimation, game, "_ZN12CAnimManager14BlendAnimationEP7RpClump12AssocGroupId11AnimationIdf");
    SETSYM_TO(IsAlive, game, "_ZNK4CPed7IsAliveEv");
    SETSYM_TO(GetVehicle, game, "_ZN6CPools10GetVehicleEi");
    SETSYM_TO(ppVehiclePool, game, "_ZN6CPools15ms_pVehiclePoolE");
    Log("cek mati: %s, cek kendaraan: %s", IsAlive ? "ok" : "TIDAK ADA", GetVehicle && ppVehiclePool ? "ok" : "TIDAK ADA");
    SETSYM_TO(ppPedPool, game, "_ZN6CPools11ms_pPedPoolE");

    if (!FindPlayerPed || !FindPlayerVehicle || !GetPed || !UpdateRwMatrix || !UpdateRwFrame || !ppPedPool || !LineOfSight || !BlendAnimation || (!GetHierarchy && !FrameHierarchy))
    {
        Log("Simbol hilang: %d %d %d %d %d %d", !FindPlayerPed, !FindPlayerVehicle, !GetPed, !UpdateRwMatrix, !UpdateRwFrame, !ppPedPool);
        Log("LineOfSight hilang: %d, BlendAnimation hilang: %d", !LineOfSight, !BlendAnimation);
        Log("Hierarchy hilang: %d %d", !GetHierarchy, !FrameHierarchy);
        return;
    }

    Log("cara hierarchy: %s", GetHierarchy ? "clump" : "frame");
    PhysInit();
    LoadConfig();
    HOOKSYM(UpdateRpHAnim, game, "_ZN7CEntity13UpdateRpHAnimEv");
    HOOKSYM(DamageEvent, game, "_ZN7CWeapon19GenerateDamageEventEP4CPedP7CEntity11eWeaponTypei14ePedPieceTypesi");
    Log("hook tembakan: %s", aml->GetSym(game, "_ZN7CWeapon19GenerateDamageEventEP4CPedP7CEntity11eWeaponTypei14ePedPieceTypesi") ? "ok" : "TIDAK ADA");
    HOOKSYM(GameProcess, game, "_ZN5CGame7ProcessEv");
    Log("JoltBump siap");
}
