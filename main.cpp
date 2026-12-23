// CrashForm v0.1 - plugin AML pengintai untuk GTA SA Android
// Mencatat benturan mobil (titik, arah, kekuatan) dan isi mentah struktur geometri
// ke log, untuk merancang deformasi vertex. Belum mengubah apa pun pada mobil.
// STATUS: BELUM DIUJI.

#include <mod/amlmod.h>
#include <mod/logger.h>
#include <mod/config.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
#include <sys/mman.h>

MYMODCFG(net.user.crashform, CrashForm, 0.1, Kamu)

#define LOG_FILE  "/sdcard/Android_unprotected/data/com.rockstargames.gtasa/configs/crashform_log.txt"
#define OFF_ENTITY_CLUMP   0x18   // CEntity::m_pRwObject
#define OFF_ENTITY_MATRIX  0x14   // CPlaceable::m_matrix (pointer)
#define OFF_MATRIX_POS     0x30
#define OFF_ATOMIC_GEOM    0x18   // RpAtomic::geometry (dugaan) - VERIFIKASI
#define MAX_IMPACT_LOG     14
#define MAX_DUMP_IMPACTS   2
#define MAX_ATOMIC_DUMP    4

typedef void* (*AtomicCB_t)(void*, void*);
typedef void* (*ForAllAtomics_t)(void*, AtomicCB_t, void*);

static void* hGTASA = nullptr;
static ForAllAtomics_t ForAllAtomics = nullptr;
static int impactLog = 0, dumpImpacts = 0, atomicIdx = 0;

static void Log(const char* fmt, ...)
{
    FILE* f = fopen(LOG_FILE, "a");
    if (!f) return;
    va_list ap; va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static bool Readable(uintptr_t p)
{
    unsigned char v;
    return mincore((void*)(p & ~(uintptr_t)4095), 4096, &v) == 0;
}

static bool RangeReadable(uintptr_t p, int len)
{
    return p && Readable(p) && Readable(p + len - 1);
}

static void DumpWords(const char* tag, uintptr_t p, int from, int to)
{
    if (!RangeReadable(p, to)) { Log("%s: tidak terbaca (%08x)", tag, (unsigned)p); return; }
    char buf[600];
    int n = 0;
    for (int o = from; o < to && n < (int)sizeof(buf) - 12; o += 4)
        n += snprintf(buf + n, sizeof(buf) - n, "%08x ", *(uint32_t*)(p + o));
    Log("%s @%08x [0x%x..0x%x]: %s", tag, (unsigned)p, from, to, buf);
}

static void* AtomicCB(void* atomic, void* data)
{
    (void)data;
    if (atomicIdx < MAX_ATOMIC_DUMP)
    {
        atomicIdx++;
        DumpWords("atomic", (uintptr_t)atomic, 0, 0x40);
        if (RangeReadable((uintptr_t)atomic, 0x20))
        {
            uintptr_t geo = *(uintptr_t*)((uintptr_t)atomic + OFF_ATOMIC_GEOM);
            DumpWords("geometry", geo, 0, 0x70);
        }
    }
    return atomic;
}

// CAutomobile::VehicleDamage(float, unsigned short, CEntity*, CVector*, CVector*, eWeaponType)
DECL_HOOKv(VehicleDamageHook, void* self, float intensity, unsigned short comp,
           void* damager, float* coors, float* dir, int weapon)
{
    if (impactLog < MAX_IMPACT_LOG)
    {
        impactLog++;
        float c[3] = {0,0,0}, d[3] = {0,0,0}, p[3] = {0,0,0};
        if (coors && RangeReadable((uintptr_t)coors, 12)) { c[0]=coors[0]; c[1]=coors[1]; c[2]=coors[2]; }
        if (dir   && RangeReadable((uintptr_t)dir,   12)) { d[0]=dir[0];   d[1]=dir[1];   d[2]=dir[2]; }
        uintptr_t m = *(uintptr_t*)((uintptr_t)self + OFF_ENTITY_MATRIX);
        if (m && RangeReadable(m + OFF_MATRIX_POS, 12))
        { p[0] = *(float*)(m+OFF_MATRIX_POS); p[1] = *(float*)(m+OFF_MATRIX_POS+4); p[2] = *(float*)(m+OFF_MATRIX_POS+8); }

        Log("Benturan #%d: mobil=%08x intensitas=%.2f komponen=%u senjata=%d damager=%08x",
            impactLog, (unsigned)(uintptr_t)self, intensity, (unsigned)comp, weapon, (unsigned)(uintptr_t)damager);
        Log("   titik=(%.2f %.2f %.2f) arah=(%.2f %.2f %.2f) posisi mobil=(%.2f %.2f %.2f)",
            c[0], c[1], c[2], d[0], d[1], d[2], p[0], p[1], p[2]);

        if (dumpImpacts < MAX_DUMP_IMPACTS && ForAllAtomics)
        {
            dumpImpacts++;
            void* clump = *(void**)((uintptr_t)self + OFF_ENTITY_CLUMP);
            Log("   clump=%08x, membaca atomic:", (unsigned)(uintptr_t)clump);
            if (clump && RangeReadable((uintptr_t)clump, 0x20))
            {
                atomicIdx = 0;
                ForAllAtomics(clump, AtomicCB, nullptr);
            }
        }
    }
    VehicleDamageHook(self, intensity, comp, damager, coors, dir, weapon);
}

extern "C" void OnModLoad()
{
    logger->SetTag("CrashForm");

    hGTASA = aml->GetLibHandle("libGTASA.so");
    if (!hGTASA) { logger->Error("libGTASA.so tidak ditemukan"); return; }

    uintptr_t aVD  = aml->GetSym(hGTASA,
        "_ZN11CAutomobile13VehicleDamageEftP7CEntityP7CVectorS3_11eWeaponType");
    uintptr_t aFA  = aml->GetSym(hGTASA,
        "_Z20RpClumpForAllAtomicsP7RpClumpPFP8RpAtomicS2_PvES3_");

    Log("CrashForm v0.1 aktif (VehicleDamage=%u ForAllAtomics=%u)", (unsigned)aVD, (unsigned)aFA);
    if (!aVD) { Log("VehicleDamage tidak ketemu: tidak ada yang dicatat"); return; }
    if (!aFA) Log("RpClumpForAllAtomics tidak ketemu: struktur geometri tidak akan dibaca");

    ForAllAtomics = (ForAllAtomics_t)aFA;
    HOOK(VehicleDamageHook, aVD);
}
