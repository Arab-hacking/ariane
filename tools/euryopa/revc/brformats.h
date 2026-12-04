// brformats.h — конвертация форматов Black Russia -> GTA SA (общий код для brmod.asi и brmod_convert.exe)
//   .mod -> .dff  (TEA-дешифровка + нормализация RenderWare-потока в 3.6.0.3 / SA)
//   .cls -> .col  (CLST -> COL3)
//   .ani -> .ifp  (только для старого shim-варианта с лишним словом @+36;
//                  обычные мобильные ANP3 уже являются IFP)
#pragma once
#include "AnimFileHeader.h"
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cmath>
#include <vector>
#include <string>
#include <functional>

namespace br {

typedef std::function<void(const char*)> LogFn;

// ---------------------------------------------------------------------------
// .mod : TEA-подобный шифр (транскрипция libblackrussia-client.so @ 0xC34DD8)
// ---------------------------------------------------------------------------
static const uint32_t MOD_MAGIC   = 0xAB921033;
static const uint32_t MOD_KEY_XOR = 0x12913AFB;
static const uint32_t MOD_KEY_RAW[4] = { 0x6ED9EE7A, 0x930C666B, 0x930E166B, 0x4709EE79 };
static const uint32_t MOD_HDR   = 0x1C;
static const uint32_t MOD_BLOCK = 0x800;

static inline uint32_t ror32(uint32_t x, int r) { return (x >> r) | (x << (32 - r)); }
static inline uint32_t rd32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
static inline uint16_t rd16(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return v; }
static inline void     wr32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }

enum {
    rwSTRUCT = 0x01, rwSTRING = 0x02, rwEXTENSION = 0x03, rwCAMERA = 0x05, rwTEXTURE = 0x06,
    rwMATERIAL = 0x07, rwMATLIST = 0x08, rwFRAMELIST = 0x0E, rwGEOMETRY = 0x0F, rwCLUMP = 0x10,
    rwLIGHT = 0x12, rwATOMIC = 0x14, rwGEOMLIST = 0x1A, rwUVANIMDICT = 0x2B,
};
static const uint32_t SA_LIBID = 0x1803FFFF;   // 3.6.0.3 build 0xFFFF

static inline uint32_t libidToVersion(uint32_t libid) {
    if (libid & 0xFFFF0000) return (((libid >> 14) & 0x3FF00) + 0x30000) | ((libid >> 16) & 0x3F);
    return libid << 8;
}

static inline bool isMod(const uint8_t* buf, size_t size) { return size >= MOD_HDR && rd32(buf) == MOD_MAGIC; }

static inline void tea_decrypt(uint8_t* data, uint32_t len, const uint32_t k[4], uint32_t rounds = 8) {
    const uint32_t delta = 0x9E3779B9;
    for (uint32_t off = 0; off + 8 <= len; off += 8) {
        uint32_t v0 = rd32(data + off), v1 = rd32(data + off + 4);
        uint32_t sum = delta * rounds;
        for (uint32_t r = 0; r < rounds; r++) {
            v1 -= ((k[2] + (v0 << 4)) ^ (k[3] + (v0 >> 5))) ^ (v0 + sum);
            uint32_t s2 = sum + v1;
            sum -= delta;
            v0 -= ((k[0] + (v1 << 4)) ^ s2) ^ (k[1] + (v1 >> 5));
        }
        wr32(data + off, v0); wr32(data + off + 4, v1);
    }
}

// Варианты вывода ключа/раундов. 0 — канонический (libblackrussia-client.so). Остальные пробуются
// автоматически, если после расшифровки первые байты не похожи на RW CLUMP (на случай смены ключа в новом клиенте).
static const int MOD_KEY_VARIANTS = 15;
static inline void modKey(int variant, uint32_t key[4], uint32_t& rounds) {
    int kv = variant % 5, rv = variant / 5;
    rounds = rv == 0 ? 8 : (rv == 1 ? 16 : 32);
    for (int i = 0; i < 4; i++) {
        uint32_t t = MOD_KEY_RAW[i];
        switch (kv) {
        default: key[i] = ror32(t ^ MOD_KEY_XOR, 19); break;
        case 1:  key[i] = t; break;
        case 2:  key[i] = t ^ MOD_KEY_XOR; break;
        case 3:  key[i] = ror32(t, 19); break;
        case 4:  key[i] = ror32(t ^ MOD_KEY_XOR, 13); break;   // = rol 19
        }
    }
}

// Похоже ли начало буфера на RW-поток (CLUMP или UV-anim dict с разумным размером и libid)
static inline bool looksLikeRwStream(const uint8_t* p, uint32_t maxSize) {
    uint32_t id = rd32(p), sz = rd32(p + 4), lib = rd32(p + 8);
    if (id != rwCLUMP && id != rwUVANIMDICT) return false;
    (void)maxSize;                                   // размер корня у части BR-файлов завышен — не критерий
    if (sz < 12 || sz > 512u * 1024 * 1024) return false;
    uint32_t v = libidToVersion(lib);
    return v >= 0x30000 && v <= 0x3FFFF;
}

// Подбор варианта ключа по первым 16 байтам зашифрованного payload (TEA без сцепления — блоки независимы).
// Возвращает номер варианта или -1. -2 = payload вообще не зашифрован.
// maxPayload — верхняя граница размера RW-потока (0 = bufSize); нужно, когда прочитан только заголовок.
static inline int detectModKeyVariant(const uint8_t* buf, uint32_t bufSize, uint32_t maxPayload = 0) {
    if (bufSize < MOD_HDR + 16) return -1;
    if (!maxPayload) maxPayload = bufSize;
    if (looksLikeRwStream(buf + MOD_HDR, maxPayload)) return -2;
    for (int v = 0; v < MOD_KEY_VARIANTS; v++) {
        uint8_t t[16]; memcpy(t, buf + MOD_HDR, 16);
        uint32_t key[4], rounds; modKey(v, key, rounds);
        tea_decrypt(t, 16, key, rounds);
        if (looksLikeRwStream(t, maxPayload)) return v;
    }
    return -1;
}

// Расшифровка на месте. Возвращает длину полезных данных (0 = не .mod / ошибка).
// После вызова buf[0..len) — сырой RW-поток (ещё не нормализованный).
static inline uint32_t decryptModInplace(uint8_t* buf, uint32_t bufSize, std::string* warn = nullptr, int variant = 0) {
    if (!isMod(buf, bufSize)) return 0;
    uint32_t length = rd32(buf + 4), nBlocks = rd32(buf + 8);
    uint32_t enc = nBlocks * MOD_BLOCK;
    if (MOD_HDR + enc > bufSize) {
        if (warn) { char t[160]; snprintf(t, sizeof t, "header says %u blocks (%u bytes) but buffer is %u bytes - truncating", nBlocks, enc, bufSize); *warn = t; }
        enc = bufSize - MOD_HDR;
    }
    if (variant >= 0) {
        uint32_t key[4], rounds; modKey(variant, key, rounds);
        for (uint32_t off = 0; off + MOD_BLOCK <= enc; off += MOD_BLOCK) tea_decrypt(buf + MOD_HDR + off, MOD_BLOCK, key, rounds);
    }
    if (length > bufSize - MOD_HDR) length = bufSize - MOD_HDR;
    memmove(buf, buf + MOD_HDR, length);
    return length;
}

// Диагностическая строка по .mod, который не удалось расшифровать
static inline std::string modDiag(const uint8_t* buf, uint32_t bufSize) {
    char t[512]; std::string s;
    snprintf(t, sizeof t, "file=%u hdr: length=%u blocks=%u (=%u bytes) reserved=", bufSize, rd32(buf + 4), rd32(buf + 8), rd32(buf + 8) * MOD_BLOCK); s = t;
    for (int i = 0; i < 16; i++) { snprintf(t, sizeof t, "%02X", buf[12 + i]); s += t; }
    s += " enc[0..16)=";
    for (int i = 0; i < 16 && MOD_HDR + i < bufSize; i++) { snprintf(t, sizeof t, "%02X", buf[MOD_HDR + i]); s += t; }
    // A .mod can be as short as the 0x1C header check that admitted it;
    // only decrypt what is actually there.
    uint8_t d[16] = { 0 };
    size_t dn = bufSize > MOD_HDR ? bufSize - MOD_HDR : 0;
    if (dn > 16) dn = 16;
    memcpy(d, buf + MOD_HDR, dn);
    uint32_t key[4], rounds; modKey(0, key, rounds); tea_decrypt(d, 16, key, rounds);
    s += " dec0[0..16)=";
    for (int i = 0; i < 16; i++) { snprintf(t, sizeof t, "%02X", d[i]); s += t; }
    return s;
}

// ---------------------------------------------------------------------------
// RenderWare stream: нормализация в формат SA (3.6.0.3, libid 0x1803FFFF)
// ---------------------------------------------------------------------------
struct RwNode {
    uint32_t id = 0, libid = 0;
    std::vector<uint8_t> data;       // если leaf
    std::vector<RwNode> kids;        // если контейнер
    bool container = false;
    size_t serializedSize() const {
        if (!container) return 12 + data.size();
        size_t s = 12; for (auto& k : kids) s += k.serializedSize(); return s;
    }
};

// BR pbrTerrain (matfx тип 10 без diffuse): маска (RGBA-веса, имя = имя модели, lnd_mask/) + 4 тайловых слоя landscapeMapR/G/B/A.
// В DFF наружу выносится текстура с именем маски; сборщик TXD (brtex::bakeTerrain) вместо маски кладёт запечённый композит.
struct TerrainRecipe { std::string tex; std::string layers[4]; float scale[4] = { 1, 1, 1, 1 }; float extent = 0, extentX = 0, extentY = 0; };   // extentX/extentY/extent: размер чанка по XY (м) — шейдер BR тайлит слои по мировым XY/5
struct RwFixStats { int chunks = 0, versionsChanged = 0, geomFixed = 0, geomWithFloats = 0, geomUnknown = 0, texNamesFixed = 0, rootSizeFixed = 0, lenientFixes = 0, matfxFixed = 0, longNames = 0, matfxTexFixed = 0, matfxTexExtracted = 0, fx2dDropped = 0, schemaFixes = 0, binmeshDropped = 0, terrain = 0, planarUv = 0, landscapeSingleLayer = 0; float landscapeSingleScale = 1.f; uint32_t srcVersion = 0; std::vector<TerrainRecipe> recipes; };
// Имя текстуры в нормальной форме (как в TXD/при поиске .btx): нижний регистр, без расширения, не длиннее 31 символа
static inline std::string normTexName(std::string l) {
    for (auto& c : l) c = (char)tolower((unsigned char)c);
    size_t dot = l.find_last_of('.');
    if (dot != std::string::npos && dot > 0) { std::string e = l.substr(dot + 1); if (e == "png" || e == "dds" || e == "tga" || e == "bmp" || e == "jpg" || e == "jpeg" || e == "btx") l.resize(dot); }
    if (l.size() > 31) l.resize(31);
    return l;
}
static const uint32_t rw2DFX = 0x0253F2F8;        // 2d Effect (geometry extension)
static const uint32_t rwEXTRAVERTCOL = 0x0253F2F9;// ExtraVertColors (night prelit, geometry extension)
static const uint32_t rwMATFX = 0x120;          // RpMatFX (material/atomic extension)
static const uint32_t rwBRMAT = 0x52424D54;     // 'RBMT': Black Russia material metadata plugin

enum BrMatFlag : uint32_t {
    BR_MAT_OPACITY_BLEND   = 1u << 0, // opacityMode == 1
    BR_MAT_OPACITY_CUTOUT  = 1u << 1, // opacityMode == 2
    BR_MAT_SMOOTH_ALPHA    = 1u << 2, // opacityMode == 1 || opacityMode == 2 (0x04)
    BR_MAT_TWO_SIDED       = 1u << 3, // isTwoSided != 0 (0x08)
    BR_MAT_BILLBOARD       = 1u << 5, // billboardMode != 0 (0x20)
    BR_MAT_BILLBOARD_AXIS  = 1u << 6, // billboardMode == 1 (0x40)
    BR_MAT_EMISSIVE        = 1u << 8,
    BR_MAT_LIGHTMAP        = 1u << 9,
    BR_MAT_FOLIAGE         = 1u << 10,
    BR_MAT_TERRAIN         = 1u << 11,
    BR_MAT_VEHICLE         = 1u << 12,
    BR_MAT_BUILDING        = 1u << 13,
    BR_MAT_HAS_EMISSION    = 1u << 14,
};

struct BrMatExtData {
    uint32_t version = 1;
    uint32_t flags = 0;
    float emissionColor[4] = { 1.f, 1.f, 1.f, 1.f };
    float emissionStrength = 1.f;
    float emissionPulse = 0.f;
    float reserved = 0.f;
    char emissionTex[32] = {};
    char lightMapTex[32] = {};
};

static inline bool isContainerId(uint32_t id) {
    switch (id) {
    case rwEXTENSION: case rwCAMERA: case rwTEXTURE: case rwMATERIAL: case rwMATLIST: case rwFRAMELIST:
    case rwGEOMETRY: case rwCLUMP: case rwLIGHT: case rwATOMIC: case rwGEOMLIST: case rwUVANIMDICT:
        return true;
    default: return false;
    }
}

static inline bool parseChildren(const uint8_t* p, size_t n, std::vector<RwNode>& out, int depth);
static thread_local bool g_rwLenient = false;     // терпимый разбор: чанк, вылезающий за родителя, обрезается; хвост < 12 байт игнорируется
static thread_local int  g_rwLenientFixes = 0;

static inline bool parseNode(const uint8_t* p, size_t n, RwNode& node, size_t& consumed, int depth) {
    if (n < 12) return false;
    node.id = rd32(p); uint32_t size = rd32(p + 4); node.libid = rd32(p + 8);
    if (size > n - 12) { if (!g_rwLenient) return false; size = (uint32_t)(n - 12); g_rwLenientFixes++; }
    consumed = 12 + size;
    node.container = false;
    if (depth < 32 && isContainerId(node.id) && size >= 12) {
        std::vector<RwNode> kids;
        if (parseChildren(p + 12, size, kids, depth + 1)) { node.container = true; node.kids.swap(kids); return true; }
    }
    node.data.assign(p + 12, p + 12 + size);
    return true;
}

static inline bool parseChildren(const uint8_t* p, size_t n, std::vector<RwNode>& out, int depth) {
    size_t off = 0;
    while (off < n) {
        if (n - off < 12) { if (g_rwLenient) { g_rwLenientFixes++; return true; } return false; }
        RwNode k; size_t c = 0;
        if (!parseNode(p + off, n - off, k, c, depth)) return false;
        out.push_back(std::move(k)); off += c;
    }
    return off == n;
}

// Диагностика: первый чанк, размер которого не помещается в родителя (для журнала)
static inline std::string rwTreeDiag(const uint8_t* p, size_t n, size_t base = 0, int depth = 0) {
    size_t off = 0; char t[160];
    while (off + 12 <= n) {
        uint32_t id = rd32(p + off), sz = rd32(p + off + 4);
        if (sz > n - off - 12) { snprintf(t, sizeof t, "chunk 0x%X at 0x%zX size %u exceeds parent (%zu left)", id, base + off, sz, n - off - 12); return t; }
        if (depth < 32 && isContainerId(id) && sz >= 12) { std::string d = rwTreeDiag(p + off + 12, sz, base + off + 12, depth + 1); if (!d.empty()) return d; }
        off += 12 + sz;
    }
    if (off != n) { snprintf(t, sizeof t, "%zu trailing bytes at 0x%zX", n - off, base + off); return t; }
    return "";
}

static inline void writeNode(const RwNode& node, std::vector<uint8_t>& out) {
    size_t hdr = out.size(); out.resize(hdr + 12);
    wr32(&out[hdr], node.id); wr32(&out[hdr + 8], node.libid);
    if (node.container) for (auto& k : node.kids) writeNode(k, out);
    else out.insert(out.end(), node.data.begin(), node.data.end());
    wr32(&out[hdr + 4], (uint32_t)(out.size() - hdr - 12));
}

// Размер тела geometry-struct для заданной раскладки. withFloats — есть ли 12 байт surface props (RW < 3.4)
static inline uint64_t geometryStructSize(const uint8_t* d, size_t n, bool withFloats) {
    if (n < 16) return 0;
    uint32_t flags = rd32(d), numTris = rd32(d + 4), numVerts = rd32(d + 8), numMorph = rd32(d + 12);
    uint64_t sz = 16 + (withFloats ? 12 : 0);
    if (!(flags & 0x01000000)) {                            // !rpGEOMETRYNATIVE
        uint32_t numTex = (flags >> 16) & 0xFF;
        if (numTex == 0) numTex = (flags & 0x04 ? 1 : 0) + (flags & 0x80 ? 2 : 0);
        if (flags & 0x08) sz += (uint64_t)numVerts * 4;    // prelit
        sz += (uint64_t)numTex * numVerts * 8;
        sz += (uint64_t)numTris * 8;
    }
    size_t off = (size_t)sz;
    for (uint32_t m = 0; m < numMorph; m++) {
        if (off + 24 > n) return 0;
        uint32_t hasV = rd32(d + off + 16), hasN = rd32(d + off + 20);
        sz += 24; off += 24;
        if (hasV) { sz += (uint64_t)numVerts * 12; off += numVerts * 12; }
        if (hasN) { sz += (uint64_t)numVerts * 12; off += numVerts * 12; }
        if (off > n) return 0;
    }
    return sz;
}

// ---------------------------------------------------------------------------
// Проверка файла как игровой модели: корень — clump, есть хотя бы одна
// непустая geometry, у geometry есть материалы, и объявленные данные
// помещаются в файл. Расклады: новые (geometry внутри atomic) и старые BR
// (geometries в clump-уровневом GEOMLIST, атомики ссылаются по индексу —
// атомики без своей geometry там легитимны). Пустые заглушки клиента (clump
// в ~200-1200 байт вообще без geometry — так клиент хранит неиспользуемые
// оружие/транспорт, напр. rocketla/seaspar) и обрезанные модели отсеиваются
// ДО передачи игре: иначе игра падает позже — уже в рендере/стриминге, без
// внятного следа в журнале. Политика — только положительные находки: если
// дерево не разобралось, модель НЕ бракуем (её читает игра, как раньше).
// ---------------------------------------------------------------------------

// один чанк: заголовок 12 байт — ровно тот формат, в который наш нормализатор
// приводит файлы и который читает игра (проверено на сотнях моделей клиента)
struct BrChunk { uint32_t id; const uint8_t* p; uint32_t len; };

static inline bool brChunkAt(const uint8_t* p, const uint8_t* end, BrChunk& c, const uint8_t*& next) {
    if (end - p < 12) return false;
    c.id = rd32(p);
    uint32_t size = rd32(p + 4);
    if (size > (uint32_t)(end - p - 12)) return false;
    c.p = p + 12; c.len = size;
    next = p + 12 + size;
    return true;
}

// ищет в детях чанка rwSTRUCT и возвращает его данные
static inline bool brFindStruct(const uint8_t* p, const uint8_t* end, const uint8_t*& sd, uint32_t& slen) {
    const uint8_t* q = p;
    while (q < end) {
        BrChunk k; const uint8_t* after;
        if (!brChunkAt(q, end, k, after)) return false;
        q = after;
        if (k.id == rwSTRUCT) { sd = k.p; slen = k.len; return true; }
    }
    return false;
}

// проверка одной geometry (чанк rwGEOMETRY): не обрезана; возвращает nonEmpty=true, если есть реальные грани
// (либо в legacy-массиве треугольников rwSTRUCT, либо в расширении BinMeshPLG 0x050E).
static inline bool brCheckGeometry(const BrChunk& geom, bool& nonEmpty, std::string& emptyWhy, std::string& why) {
    nonEmpty = false;
    char t[160];
    const uint8_t* g = geom.p; const uint8_t* gend = geom.p + geom.len;
    const uint8_t* sd = nil; uint32_t slen = 0, numMats = 1;
    const uint8_t* binMesh = nil; uint32_t binMeshLen = 0;
    bool hasNativeData = false;
    while (g < gend) {
        BrChunk gk; const uint8_t* gkafter;
        if (!brChunkAt(g, gend, gk, gkafter)) break;
        g = gkafter;
        if (gk.id == rwMATLIST) {
            const uint8_t* msd; uint32_t mlen;
            if (brFindStruct(gk.p, gk.p + gk.len, msd, mlen) && mlen >= 4)
                numMats = rd32(msd);
        } else if (gk.id == rwEXTENSION) {
            const uint8_t* e = gk.p; const uint8_t* eend = gk.p + gk.len;
            while (e < eend) {
                BrChunk ek; const uint8_t* eafter;
                if (!brChunkAt(e, eend, ek, eafter)) break;
                e = eafter;
                if (ek.id == 0x050E) { binMesh = ek.p; binMeshLen = ek.len; }
                else if (ek.id == 0x0510 && ek.len > 0) hasNativeData = true;
            }
        }
    }
    if (!brFindStruct(geom.p, gend, sd, slen)) { nonEmpty = true; return true; }    // без struct не судим
    if (slen < 16) {
        snprintf(t, sizeof t, "a geometry struct is too small (%u bytes)", slen);
        why = t;
        return false;
    }
    uint32_t flags = rd32(sd), numTris = rd32(sd + 4), numVerts = rd32(sd + 8), numMorph = rd32(sd + 12);
    bool native = (flags & 0x01000000) != 0;
    if (numVerts > 0x10000) {
        snprintf(t, sizeof t, "a geometry declares too many vertices (%u)", numVerts);
        why = t;
        return false;
    }
    if (numMorph > 16) {
        snprintf(t, sizeof t, "a geometry declares too many morph targets (%u)", numMorph);
        why = t;
        return false;
    }
    if (!native && numVerts > 0) {
        uint64_t e0 = geometryStructSize(sd, slen, false);
        uint64_t e1 = geometryStructSize(sd, slen, true);
        bool fits = (e0 > 0 && e0 <= slen) || (e1 > 0 && e1 <= slen);
        if (!fits) {
            snprintf(t, sizeof t, "a geometry declares more data (%u verts, %u tris) than the file holds - the model is truncated", numVerts, numTris);
            why = t;
            return false;
        }
    }
    if (!native && numTris > 0) {
        // librw builds meshes by bucketing triangles under their material
        // index, guarded only by an assert; a triangle naming a material
        // the list does not have writes outside the bucket array while
        // streaming. Zero materials with triangles is that same write.
        if (numMats == 0) {
            why = "a geometry declares triangles but no materials";
            return false;
        }
        // The material ids themselves are only judged when the struct
        // layout is pinned exactly (one size variant reproduces the chunk
        // byte for byte); anything else keeps the policy of not judging
        // what could not be parsed.
        uint64_t e0 = geometryStructSize(sd, slen, false);
        uint64_t e1 = geometryStructSize(sd, slen, true);
        if (e0 == slen || e1 == slen) {
            bool withF = e0 != slen;
            uint32_t numTex = (flags >> 16) & 0xFF;
            if (numTex == 0) numTex = (flags & 0x04 ? 1 : 0) + (flags & 0x80 ? 2 : 0);
            size_t triOff = 16 + (withF ? 12 : 0)
                + ((flags & 0x08) ? (size_t)numVerts * 4 : 0)
                + (size_t)numTex * numVerts * 8;
            for (uint32_t ti = 0; ti < numTris; ti++) {
                uint32_t matId = rd16(sd + triOff + (size_t)ti * 8 + 4);
                if (matId >= numMats) {
                    snprintf(t, sizeof t, "a geometry triangle names material %u of %u", matId, numMats);
                    why = t;
                    return false;
                }
            }
        }
    }

    uint32_t binMeshTris = 0;
    if (binMesh != nil) {
        if (binMeshLen < 12) {
            why = "a geometry has a truncated BinMesh extension";
            return false;
        }
        uint32_t meshFlags = rd32(binMesh), nSplit = rd32(binMesh + 4), totalIdx = rd32(binMesh + 8);
        if (!native) {
            if ((meshFlags & ~1u) != 0) {
                why = "a geometry has an unsupported BinMesh primitive type";
                return false;
            }
            size_t o = 12;
            uint32_t sum = 0;
            for (uint32_t sI = 0; sI < nSplit; sI++) {
                if (o + 8 > binMeshLen) {
                    why = "a geometry has a truncated BinMesh split header";
                    return false;
                }
                uint32_t cnt = rd32(binMesh + o), mi = rd32(binMesh + o + 4);
                o += 8;
                if ((numMats && mi >= numMats) || o + (size_t)cnt * 4 > binMeshLen) {
                    why = "a geometry has an out-of-bounds BinMesh split";
                    return false;
                }
                if ((meshFlags & 1u) == 0 && (cnt % 3u) != 0) {
                    why = "a geometry has an incomplete BinMesh triangle list";
                    return false;
                }
                for (uint32_t k = 0; k < cnt; k++) {
                    if (rd32(binMesh + o + (size_t)k * 4) >= numVerts) {
                        why = "a geometry has a BinMesh vertex index out of range";
                        return false;
                    }
                }
                if ((meshFlags & 1u) != 0) {
                    for (uint32_t k = 0; k + 2 < cnt; k++) {
                        uint32_t i0 = rd32(binMesh + o + (size_t)k * 4);
                        uint32_t i1 = rd32(binMesh + o + (size_t)(k + 1) * 4);
                        uint32_t i2 = rd32(binMesh + o + (size_t)(k + 2) * 4);
                        if (i0 != i1 && i1 != i2 && i0 != i2)
                            binMeshTris++;
                    }
                } else {
                    for (uint32_t k = 0; k + 2 < cnt; k += 3) {
                        uint32_t i0 = rd32(binMesh + o + (size_t)k * 4);
                        uint32_t i1 = rd32(binMesh + o + (size_t)(k + 1) * 4);
                        uint32_t i2 = rd32(binMesh + o + (size_t)(k + 2) * 4);
                        if (i0 != i1 && i1 != i2 && i0 != i2)
                            binMeshTris++;
                    }
                }
                o += (size_t)cnt * 4;
                sum += cnt;
            }
            if (o != binMeshLen || sum != totalIdx) {
                why = "a geometry has an inconsistent BinMesh index count";
                return false;
            }
        } else if (hasNativeData && totalIdx >= 3) {
            binMeshTris = (meshFlags & 1u) ? (totalIdx - 2) : (totalIdx / 3);
        }
    }

    uint32_t effectiveTris = numTris ? numTris : binMeshTris;
    if (numVerts == 0 || effectiveTris == 0) {
        if (emptyWhy.empty()) {
            snprintf(t, sizeof t, "a geometry is empty (%u verts, %u tris) - an empty model stub", numVerts, effectiveTris);
            emptyWhy = t;
        }
        return true;
    }
    if (numMats == 0) {
        if (emptyWhy.empty()) {
            snprintf(t, sizeof t, "a geometry has no materials - an empty model stub");
            emptyWhy = t;
        }
        return true;
    }
    nonEmpty = true;
    return true;
}

// ищет в детях чанка все geometry и проверяет каждую; возвращает число проверенных
static inline int brCheckGeometriesIn(const uint8_t* p, const uint8_t* end, int& nonEmptyCount, std::string& emptyWhy, std::string& why) {
    int n = 0;
    const uint8_t* q = p;
    while (q < end) {
        BrChunk k; const uint8_t* after;
        if (!brChunkAt(q, end, k, after)) break;
        q = after;
        if (k.id != rwGEOMETRY) continue;
        n++;
        bool nonEmpty = false;
        if (!brCheckGeometry(k, nonEmpty, emptyWhy, why)) return -n;   // отрицательное — уже с ошибкой
        if (nonEmpty) nonEmptyCount++;
    }
    return n;
}

static inline bool validateClumpForGame(const uint8_t* p, size_t n, std::string& why) {
    why.clear();
    char t[160];
    if (n < 12) { why = "the file is too small to be a model"; return false; }
    const uint8_t* end = p + n;
    BrChunk root; const uint8_t* after;
    if (!brChunkAt(p, end, root, after)) return true;      // не разобрались — не бракуем
    for (int step = 0; step < 4 && root.id == rwUVANIMDICT; step++) {
        if (!brChunkAt(after, end, root, after)) return true;
    }
    if (root.id != rwCLUMP) return true;                   // не clump — пусть решает игра

    int atomics = 0, atomicsWithGeom = 0, geomsChecked = 0, nonEmptyGeoms = 0;
    std::string emptyWhy;
    const uint8_t* q = root.p; const uint8_t* qend = root.p + root.len;
    while (q < qend) {
        BrChunk k; const uint8_t* kafter;
        if (!brChunkAt(q, qend, k, kafter)) return true;
        q = kafter;
        if (k.id == rwATOMIC) {
            atomics++;
            // geometry либо внутри атомика, либо (старый BR-расклад) в GEOMLIST уровня clump
            int own = brCheckGeometriesIn(k.p, k.p + k.len, nonEmptyGeoms, emptyWhy, why);
            if (own < 0) return false;                     // проверка geometry уже написала why
            if (own > 0) { atomicsWithGeom += own; geomsChecked += own; }
        } else if (k.id == rwGEOMLIST) {
            int gn = brCheckGeometriesIn(k.p, k.p + k.len, nonEmptyGeoms, emptyWhy, why);
            if (gn < 0) return false;
            geomsChecked += gn;
        }
    }
    if (atomics == 0) {
        snprintf(t, sizeof t, "the clump holds no atomics - an empty model stub");
        why = t;
        return false;
    }
    if (geomsChecked == 0) {
        snprintf(t, sizeof t, "the model holds no geometry - an empty model stub");
        why = t;
        return false;
    }
    // атомики без своей geometry законны только при общем GEOMLIST
    if (atomicsWithGeom == 0 && geomsChecked == 0) {
        snprintf(t, sizeof t, "the atomics hold no geometry - an empty model stub");
        why = t;
        return false;
    }
    if (nonEmptyGeoms == 0) {
        why = emptyWhy.empty() ? "a geometry is empty (0 verts, 0 tris) - an empty model stub" : emptyWhy;
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// RpMatFX (0x120) в material extension. Внутри блоба лежат ВЛОЖЕННЫЕ RW texture-чанки:
//   стандартные типы 1..6 (bump/env/dual) — по раскладке RW;
//   BR-тип 10 (Generic/PBR): u32 effectsType, u32 тип слота, затем девять словарей клиента
//   (см. parseGenericParams); здесь извлекаем только текстуры первого словаря.
// Возвращает список (offset, длина с заголовком) вложенных texture-чанков; для типа 10 ещё и ключи (albedoTex/diffuseTex/...).
struct MatFxTex { size_t off, len; std::string key; };
static inline uint32_t matfxTextures(const uint8_t* d, size_t n, std::vector<MatFxTex>& out) {
    out.clear(); if (n < 4) return 0;
    uint32_t type = rd32(d);
    auto texAt = [&](size_t off, size_t& len) -> bool {
        if (off + 12 > n || rd32(d + off) != rwTEXTURE) return false;
        uint32_t sz = rd32(d + off + 4); if ((uint64_t)off + 12 + sz > n) return false; len = 12 + sz; return true;
    };
    if (type == 9) {
        // BR terrain v1: type(9), sub(9), затем 5 x { float scale, rwTEXTURE }: 4 тайловых слоя (R,G,B,A маски) и сама маска, хвост u32 0.
        static const char* keys9[5] = { "landscapeMapR", "landscapeMapG", "landscapeMapB", "landscapeMapA", "landscapeMask" };
        size_t off = 8;
        for (int i = 0; i < 5 && off + 4 <= n; i++) {
            off += 4; size_t len; if (!texAt(off, len)) break;
            out.push_back({ off, len, keys9[i] }); off += len;
        }
        return type;
    }
    if (type == 10) {
        if (n < 12) return type;
        uint32_t nTex = rd32(d + 8); size_t off = 12;
        for (uint32_t i = 0; i < nTex && off + 4 <= n; i++) {
            uint32_t kl = rd32(d + off); off += 4; if (kl > 64 || off + kl > n) break;
            std::string key((const char*)d + off, kl); off += kl;
            size_t len; if (!texAt(off, len)) break;
            out.push_back({ off, len, key }); off += len;
        }
        return type;
    }
    if (type == 0 || type > 6) return type;
    size_t off = 4;
    for (int pass = 0; pass < 2 && off + 4 <= n; pass++) {
        uint32_t t = rd32(d + off); off += 4; size_t len;
        switch (t) {
        case 1: /* bump: coef, hasTex, [tex], hasBumpedTex, [tex] */
            if (off + 8 > n) return type;
            { uint32_t has = rd32(d + off + 4); off += 8; if (has) { if (!texAt(off, len)) return type; out.push_back({ off, len, "bump" }); off += len; } }
            if (off + 4 > n) return type;
            { uint32_t has = rd32(d + off); off += 4; if (has) { if (!texAt(off, len)) return type; out.push_back({ off, len, "bumped" }); off += len; } }
            break;
        case 2: /* env: coef, useFBalpha, hasTex, [tex] */
        case 4: /* dual: srcBlend, dstBlend, hasTex, [tex] */
            if (off + 12 > n) return type;
            { uint32_t has = rd32(d + off + 8); off += 12; if (has) { if (!texAt(off, len)) return type; out.push_back({ off, len, t == 2 ? "env" : "dual" }); off += len; } }
            break;
        case 0: case 5: break;
        default: return type;
        }
    }
    return type;
}

static inline void fixTree(RwNode& node, uint32_t parentId, RwFixStats& st);
// Проверка 2dfx-чанка по правилам ридера SA: count, затем записи {pos[12], type u32, size u32, data[size]}.
static inline bool valid2dfx(const std::vector<uint8_t>& d) {
    if (d.size() < 4) return false;
    uint32_t cnt; memcpy(&cnt, d.data(), 4);
    if (cnt == 0) return true;
    if (cnt > 256) return false;
    size_t pos = 4;
    for (uint32_t i = 0; i < cnt; i++) {
        if (pos + 20 > d.size()) return false;
        uint32_t type, sz; memcpy(&type, d.data() + pos + 12, 4); memcpy(&sz, d.data() + pos + 16, 4);
        if (type > 20 || sz > 4096 || pos + 20 + sz > d.size()) return false;
        pos += 20 + sz;
    }
    return pos == d.size();
}

// Имя (первая rwSTRING) вложенного texture-чанка внутри блоба matfx
static inline std::string matfxTexName(const uint8_t* blob, const MatFxTex& t) {
    std::vector<RwNode> nodes;
    if (!parseChildren(blob + t.off, t.len, nodes, 8) || nodes.size() != 1 || !nodes[0].container) return "";
    for (auto& k : nodes[0].kids) if (k.id == rwSTRING && !k.container) return std::string((const char*)k.data.data(), strnlen((const char*)k.data.data(), k.data.size()));
    return "";
}
// ---------------------------------------------------------------------------
// BR MatFX тип 10 «Generic material» — разбор строго по клиенту
// (readMaterialMatFX 0x158cd6c; MOD/Анализ/06). Блоб 0x120 целиком:
//   u32 effectsType (=10), затем два слота { u32 type, данные }; данные
//   Generic — ДЕВЯТЬ словарей подряд: textures, textures2, float, vec2,
//   vec3, vec4, mat4, string, int. Элемент: { u32 len, char имя[len],
//   значение }; у текстур значение — вложенный rwTEXTURE-чанк.
// Старый разбор хвоста предполагал пустые textures2 и vec2 (так во всех
// образцах BR) и рассинхронизировался бы на паках, где они заполнены.
// Дубли ключей: у клиента unordered_map — побеждает последний.
// ---------------------------------------------------------------------------
struct GenericTexEntry { std::string key; size_t off = 0, len = 0; };   // rwTEXTURE целиком, с заголовком
struct GenericVec4 { std::string key; float v[4]; };   // не std::pair<std::string, float[4]>: пара с массивом не копируется в MSVC
struct GenericParams {
    std::vector<GenericTexEntry> textures, textures2;
    std::vector<std::pair<std::string, float> > floats;
    std::vector<GenericVec4> vec4s;
    std::vector<std::pair<std::string, std::string> > strings;
    std::vector<std::pair<std::string, uint32_t> > ints;
};

#ifdef _MSC_VER
// MSVC: оптимизатор Release падает внутренней ошибкой (C1001) на блоке разбора
// Generic и конверсии MatFX ниже. Отключаем оптимизации точечно для этих функций.
#pragma optimize("", off)
#endif
static inline bool genReadStr(const uint8_t* d, size_t n, size_t& off, std::string& out) {
    if (off + 4 > n) return false;
    uint32_t kl = rd32(d + off); off += 4;
    if (kl > 4096 || off + kl > n) return false;
    out.assign((const char*)d + off, kl); off += kl; return true;
}

static inline bool genReadTexDict(const uint8_t* d, size_t n, size_t& off, std::vector<GenericTexEntry>& out) {
    if (off + 4 > n) return false;
    uint32_t cnt = rd32(d + off); off += 4;
    if (cnt > 4096) return false;
    for (uint32_t i = 0; i < cnt; i++) {
        GenericTexEntry e;
        if (!genReadStr(d, n, off, e.key)) return false;
        if (off + 12 > n || rd32(d + off) != rwTEXTURE) return false;
        uint32_t sz = rd32(d + off + 4);
        if ((uint64_t)off + 12 + sz > n) return false;
        e.off = off; e.len = 12 + (size_t)sz; out.push_back(e); off += e.len;
    }
    return true;
}

static inline bool genReadVecDict(const uint8_t* d, size_t n, size_t& off, size_t valSize, std::vector<GenericVec4>* keep) {
    if (off + 4 > n) return false;
    uint32_t cnt = rd32(d + off); off += 4;
    if (cnt > 4096) return false;
    for (uint32_t i = 0; i < cnt; i++) {
        std::string k;
        if (!genReadStr(d, n, off, k)) return false;
        if (off + valSize > n) return false;
        if (keep) { GenericVec4 e = {}; e.key = k; memcpy(e.v, d + off, std::min(valSize, sizeof(e.v))); keep->push_back(e); }
        off += valSize;
    }
    return true;
}

#ifdef _MSC_VER
__declspec(noinline)   // иначе оптимизатор Release (C1001) падает при инлайне в вызывающих
#endif
static inline bool parseGenericParams(const uint8_t* d, size_t n, GenericParams& g) {
    g = GenericParams();
    if (n < 12 || rd32(d) != 10 || rd32(d + 4) != 10) return false;   // effectsType и тип слота 0
    size_t off = 8;
    if (!genReadTexDict(d, n, off, g.textures)) return false;          // 1: textures
    if (!genReadTexDict(d, n, off, g.textures2)) return false;         // 2: textures2
    {                                                                  // 3: float
        if (off + 4 > n) return false;
        uint32_t cnt = rd32(d + off); off += 4;
        if (cnt > 4096) return false;
        for (uint32_t i = 0; i < cnt; i++) {
            std::string k; float v;
            if (!genReadStr(d, n, off, k)) return false;
            if (off + 4 > n) return false;
            memcpy(&v, d + off, 4); off += 4;
            g.floats.push_back(std::make_pair(k, v));
        }
    }
    if (!genReadVecDict(d, n, off, 8, nullptr)) return false;          // 4: vec2
    if (!genReadVecDict(d, n, off, 12, nullptr)) return false;         // 5: vec3
    if (!genReadVecDict(d, n, off, 16, &g.vec4s)) return false;        // 6: vec4
    if (!genReadVecDict(d, n, off, 64, nullptr)) return false;         // 7: mat4
    {                                                                  // 8: string
        if (off + 4 > n) return false;
        uint32_t cnt = rd32(d + off); off += 4;
        if (cnt > 4096) return false;
        for (uint32_t i = 0; i < cnt; i++) {
            std::string k, v;
            if (!genReadStr(d, n, off, k) || !genReadStr(d, n, off, v)) return false;
            g.strings.push_back(std::make_pair(k, v));
        }
    }
    {                                                                  // 9: int
        if (off + 4 > n) return false;
        uint32_t cnt = rd32(d + off); off += 4;
        if (cnt > 4096) return false;
        for (uint32_t i = 0; i < cnt; i++) {
            std::string k;
            if (!genReadStr(d, n, off, k)) return false;
            if (off + 4 > n) return false;
            uint32_t v = rd32(d + off); off += 4;
            g.ints.push_back(std::make_pair(k, v));
        }
    }
    return true;
}

static inline const GenericTexEntry* genericTex(const GenericParams& g, const char* key) {
    const GenericTexEntry* hit = nullptr;
    for (auto& e : g.textures) if (e.key == key) hit = &e;
    return hit;
}
static inline bool genericFloat(const GenericParams& g, const char* key, float& out) {
    bool hit = false;
    for (auto& e : g.floats) if (e.first == key) { out = e.second; hit = true; }
    return hit;
}
static inline bool genericVec4(const GenericParams& g, const char* key, float out[4]) {
    bool hit = false;
    for (auto& e : g.vec4s) if (e.key == key) { memcpy(out, e.v, 16); hit = true; }
    return hit;
}
static inline bool genericInt(const GenericParams& g, const char* key, uint32_t& out) {
    bool hit = false;
    for (auto& e : g.ints) if (e.first == key) { out = e.second; hit = true; }
    return hit;
}
static inline const std::string* genericString(const GenericParams& g, const char* key) {
    const std::string* hit = nullptr;
    for (auto& e : g.strings) if (e.first == key) hit = &e.second;
    return hit;
}

// float-параметр Generic (клиентский словарь №3)
static inline bool matfx10Float(const uint8_t* d, size_t n, const char* key, float& out) {
    GenericParams g;
    return parseGenericParams(d, n, g) && genericFloat(g, key, out);
}

// vec4-параметр Generic (клиентский словарь №6)
static inline bool matfx10Vec4(const uint8_t* d, size_t n, const char* key, float out[4]) {
    GenericParams g;
    return parseGenericParams(d, n, g) && genericVec4(g, key, out);
}

// Масштабы слоёв террейна типа 9 (float перед каждым из 4 слоёв)
static inline bool matfx9Scales(const uint8_t* d, size_t n, float out[4]) {
    std::vector<MatFxTex> texs; if (matfxTextures(d, n, texs) != 9) return false;
    for (auto& t : texs) { int i = t.key == "landscapeMapR" ? 0 : t.key == "landscapeMapG" ? 1 : t.key == "landscapeMapB" ? 2 : t.key == "landscapeMapA" ? 3 : -1;
        if (i >= 0 && t.off >= 4) { float f; memcpy(&f, d + t.off - 4, 4); if (f > 0.01f && f < 1000.f) out[i] = f; } }
    return true;
}

// Нормализация блоба matfx: вложенные текстуры прогоняем через fixTree (libid, имена) и пересобираем блоб.
static inline void fixMatFxBlob(std::vector<uint8_t>& data, RwFixStats& st) {
    std::vector<MatFxTex> texs; uint32_t type = matfxTextures(data.data(), data.size(), texs);
    if (type == 0 || type > 6 || texs.empty()) return;
    std::vector<uint8_t> out; size_t pos = 0; bool changed = false;
    for (auto& t : texs) {
        out.insert(out.end(), data.begin() + pos, data.begin() + t.off);
        std::vector<RwNode> nodes;
        if (parseChildren(data.data() + t.off, t.len, nodes, 8) && nodes.size() == 1 && nodes[0].container) {
            int v0 = st.versionsChanged, n0 = st.texNamesFixed + st.longNames;
            fixTree(nodes[0], rwMATERIAL, st); writeNode(nodes[0], out);
            if (st.versionsChanged != v0 || st.texNamesFixed + st.longNames != n0) changed = true;
        } else out.insert(out.end(), data.begin() + t.off, data.begin() + t.off + t.len);
        pos = t.off + t.len;
    }
    out.insert(out.end(), data.begin() + pos, data.end());
    data.swap(out);
    if (changed) st.matfxTexFixed++;
}

// Конверсия BR MatFX (типы 7..10) одного материала: Generic/terrain-семантика
// клиента + извлечение текстуры в обычный rwTEXTURE. Отдельной функцией, а не
// внутри fixTree: MSVC падает внутренней ошибкой (C1001) на разросшемся fixTree.
#ifdef _MSC_VER
#pragma optimize("", on)
#endif
#ifdef _MSC_VER
#pragma optimize("", off)
#endif
#ifdef _MSC_VER
__declspec(noinline)   // иначе оптимизатор Release (C1001) падает при инлайне в fixTree
#endif
static inline void extractGenericTexName(const uint8_t* blob, const GenericTexEntry* te, char out[32]) {
    memset(out, 0, 32);
    if (!blob || !te || te->len < 12) return;
    std::vector<RwNode> nodes;
    if (!parseChildren(blob + te->off, te->len, nodes, 8) || nodes.size() != 1 || !nodes[0].container) return;
    for (auto& k : nodes[0].kids) {
        if (k.id == rwSTRING && !k.container && !k.data.empty()) {
            std::string nm((const char*)k.data.data(), strnlen((const char*)k.data.data(), k.data.size()));
            size_t dot = nm.find('.');
            if (dot != std::string::npos && dot > 0) nm.resize(dot);
            if (nm.size() > 31) nm.resize(31);
            memcpy(out, nm.data(), nm.size());
            return;
        }
    }
}

static inline void wrf(uint8_t* p, float v) { memcpy(p, &v, 4); }

static inline RwNode buildBrMatNode(const BrMatExtData& m) {
    RwNode n;
    n.id = rwBRMAT;
    n.libid = SA_LIBID;
    n.container = false;
    n.data.assign(100, 0);
    wr32(&n.data[0], m.version);
    wr32(&n.data[4], m.flags);
    for (int i = 0; i < 4; i++) wrf(&n.data[8 + i * 4], m.emissionColor[i]);
    wrf(&n.data[24], m.emissionStrength);
    wrf(&n.data[28], m.emissionPulse);
    wrf(&n.data[32], m.reserved);
    memcpy(&n.data[36], m.emissionTex, 32);
    memcpy(&n.data[68], m.lightMapTex, 32);
    return n;
}

static inline void convertBrMatFx(RwNode& node, size_t extIdx, size_t structIdx, size_t fxIdx, bool hasTex, uint32_t type, const std::vector<MatFxTex>& texs, RwFixStats& st) {
                    RwNode extracted; bool got = false;
                    // Клиентская постобработка Generic: словарь разбираем целиком;
                    // materialName с «pbrTerrain» запрещает назначать материалу
                    // diffuse/albedo — там свои слои ландшафта (рецепт ниже).
                    GenericParams gen; bool genOk = false; bool isTerrainMat = false;
                    BrMatExtData brm; bool hasBrMat = false;
                    if (type == 10) {
                        const auto& blob0 = node.kids[extIdx].kids[fxIdx].data;
                        genOk = parseGenericParams(blob0.data(), blob0.size(), gen);
                        if (genOk) {
                            const std::string* mn = genericString(gen, "materialName");
                            isTerrainMat = (mn && mn->find("pbrTerrain") != std::string::npos);
                            if (mn) {
                                if (mn->find("emissive") != std::string::npos || mn->find("pbrEmissive") != std::string::npos) brm.flags |= BR_MAT_EMISSIVE;
                                if (mn->find("normal") != std::string::npos || mn->find("pbrNormal") != std::string::npos) brm.flags |= BR_MAT_LIGHTMAP;
                                if (mn->find("foliage") != std::string::npos || mn->find("pbrFoliage") != std::string::npos) brm.flags |= BR_MAT_FOLIAGE;
                                if (isTerrainMat || mn->find("terrain") != std::string::npos) brm.flags |= BR_MAT_TERRAIN;
                                if (mn->find("vehicle") != std::string::npos || mn->find("pbrVehicle") != std::string::npos) brm.flags |= BR_MAT_VEHICLE;
                                if (mn->find("building") != std::string::npos || mn->find("pbrBuilding") != std::string::npos ||
                                    mn->find("landMesh") != std::string::npos || mn->find("pbrLandMesh") != std::string::npos) brm.flags |= BR_MAT_BUILDING;
                            }
                            uint32_t opacityMode = 0, isTwoSided = 0, billboardMode = 0;
                            if (genericInt(gen, "opacityMode", opacityMode)) {
                                if (opacityMode == 1) brm.flags |= BR_MAT_OPACITY_BLEND | BR_MAT_SMOOTH_ALPHA;
                                else if (opacityMode == 2) brm.flags |= BR_MAT_OPACITY_CUTOUT | BR_MAT_SMOOTH_ALPHA;
                            }
                            if (genericInt(gen, "isTwoSided", isTwoSided) && isTwoSided != 0)
                                brm.flags |= BR_MAT_TWO_SIDED;
                            if (genericInt(gen, "billboardMode", billboardMode) && billboardMode != 0) {
                                brm.flags |= BR_MAT_BILLBOARD;
                                if (billboardMode == 1) brm.flags |= BR_MAT_BILLBOARD_AXIS;
                            }
                            if (const GenericTexEntry* emTe = genericTex(gen, "emissionTex")) {
                                extractGenericTexName(blob0.data(), emTe, brm.emissionTex);
                                brm.flags |= BR_MAT_EMISSIVE;
                            }
                            if (const GenericTexEntry* lmTe = genericTex(gen, "lightMapTex")) {
                                extractGenericTexName(blob0.data(), lmTe, brm.lightMapTex);
                                brm.flags |= BR_MAT_LIGHTMAP;
                            }
                            float ec[4] = { 1.f, 1.f, 1.f, 1.f };
                            float es = 1.f, ea = 1.f, ep = 0.f;
                            bool hasEc = genericVec4(gen, "emissionColor", ec);
                            bool hasEs = genericFloat(gen, "emissionStrength", es);
                            bool hasEa = genericFloat(gen, "emissionAlbedoMult", ea);
                            bool hasEp = genericFloat(gen, "emissionPulse", ep);
                            float ca = (std::isfinite(ec[3]) && ec[3] >= 0.f) ? ec[3] : 1.f;
                            float effEs = hasEs ? ((std::isfinite(es) && es >= 0.f) ? es : 0.f)
                                                : ((brm.flags & BR_MAT_EMISSIVE) ? 1.f : 0.f);
                            float emStr = ca * effEs;
                            bool realEmission = ((brm.flags & BR_MAT_EMISSIVE) != 0) ||
                                                (brm.emissionTex[0] != '\0') ||
                                                ((!mn || mn->empty()) && hasEs && emStr > 0.001f);
                            if (realEmission) {
                                for (int k = 0; k < 3; k++) {
                                    float v = std::isfinite(ec[k]) && ec[k] > 0.f ? ec[k] : 0.f;
                                    brm.emissionColor[k] = std::pow(v, 2.2f);
                                }
                                brm.emissionColor[3] = (std::isfinite(ea) && ea >= 0.f) ? ea : 1.f;
                                brm.emissionStrength = emStr;
                                brm.emissionPulse = (std::isfinite(ep) && ep >= 0.f) ? ep : 0.f;
                                brm.flags |= BR_MAT_HAS_EMISSION;
                            }
                            (void)hasEc;
                            (void)hasEa;
                            (void)hasEp;
                            hasBrMat = (brm.flags != 0 || brm.emissionTex[0] != '\0' || brm.lightMapTex[0] != '\0');
                        }
                    } else if (type == 7) {
                        for (auto& t : texs) {
                            std::string nm = normTexName(matfxTexName(node.kids[extIdx].kids[fxIdx].data.data(), t));
                            if (!nm.empty()) {
                                strncpy(brm.emissionTex, nm.c_str(), 31);
                                brm.flags |= BR_MAT_EMISSIVE;
                                hasBrMat = true;
                                break;
                            }
                        }
                    } else if (type == 8 && node.kids[extIdx].kids[fxIdx].data.size() >= 5) {
                        uint8_t mf = node.kids[extIdx].kids[fxIdx].data[4];
                        brm.flags |= (uint32_t)(mf & 0xFF);
                        hasBrMat = (brm.flags != 0);
                    }
                    {
                        const MatFxTex* pick = nullptr;
                        if (!isTerrainMat) {
                            for (auto& t : texs) { if (t.key == "diffuseTex") pick = &t; }
                            if (!pick) { for (auto& t : texs) { if (t.key == "albedoTex") pick = &t; } }
                            if (!pick) { for (auto& t : texs) { if (t.key == "baseColorTex" || t.key == "colorTex") pick = &t; } }
                        }
                        const MatFxTex* mask = nullptr; const MatFxTex* lay[4] = { nullptr, nullptr, nullptr, nullptr };
                        MatFxTex extra2[5]; int nExtra2 = 0;
                        if (!pick) {
                            // pbrTerrain: диффуза в блобе нет; наружу выносим маску (имя = имя модели), а рецепт запекания отдаём сборщику TXD
                            for (auto& t : texs) { if (t.key == "landscapeMask") mask = &t; else if (t.key == "landscapeMapR") lay[0] = &t; else if (t.key == "landscapeMapG") lay[1] = &t; else if (t.key == "landscapeMapB") lay[2] = &t; else if (t.key == "landscapeMapA") lay[3] = &t; }
                            if (genOk) {
                                auto addTex2 = [&](const char* k, const MatFxTex*& slot) {
                                    if (slot) return;
                                    for (auto& e : gen.textures2) if (e.key == k && nExtra2 < 5) {
                                        extra2[nExtra2] = { e.off, e.len, e.key };
                                        slot = &extra2[nExtra2++];
                                    }
                                };
                                addTex2("landscapeMask", mask);
                                addTex2("landscapeMapR", lay[0]);
                                addTex2("landscapeMapG", lay[1]);
                                addTex2("landscapeMapB", lay[2]);
                                addTex2("landscapeMapA", lay[3]);
                            }
                            for (int i = 0; i < 4; i++) if (lay[i] && matfxTexName(node.kids[extIdx].kids[fxIdx].data.data(), *lay[i]).empty()) lay[i] = nullptr;   // пустой слот слоя (тип 9)
                        }
                        auto readScale4 = [&](const uint8_t* blob, size_t blobSz, float sc[4]) {
                            if (type == 9) matfx9Scales(blob, blobSz, sc);
                            else if (!matfx10Vec4(blob, blobSz, "landscapeScale", sc)) {
                                matfx10Vec4(blob, blobSz, "u_terrainTileMult", sc);
                                if (genOk) {
                                    static const char* skeys[4] = { "landscapeScaleR", "landscapeScaleG", "landscapeScaleB", "landscapeScaleA" };
                                    for (int k = 0; k < 4; k++) genericFloat(gen, skeys[k], sc[k]);
                                }
                            }
                            for (int k = 0; k < 4; k++)
                                if (!std::isfinite(sc[k]) || sc[k] <= 0.01f || sc[k] > 1000.f) sc[k] = 1.f;
                        };
                        if (mask) {
                            // Рецепт регистрируем и когда у материала уже есть свой rwTEXTURE (у террейна это
                            // обычно та же маска в роли диффуза): раньше рецепт терялся вместе с hasTex, сплат
                            // не собирался и в игре была видна сырая маска. Имена берём из блоба, поэтому рецепт
                            // полезен сборщику TXD даже без разбора дерева текстуры маски.
                            const auto& blob = node.kids[extIdx].kids[fxIdx].data;
                            TerrainRecipe r; r.tex = normTexName(matfxTexName(blob.data(), *mask));
                            for (int i = 0; i < 4; i++) if (lay[i]) r.layers[i] = normTexName(matfxTexName(blob.data(), *lay[i]));
                            readScale4(blob.data(), blob.size(), r.scale);
                            if (!r.tex.empty()) { st.recipes.push_back(r); st.terrain++; }
                            if (!hasTex) pick = mask;
                        } else if (!pick) {
                            int singleIdx = 0;
                            for (int k = 0; k < 4; k++) if (lay[k]) { pick = lay[k]; singleIdx = k; break; }
                            if (!pick) {
                                for (auto& t : texs) { if (t.key.rfind("landscapeMap", 0) == 0) { pick = &t; break; } }
                            }
                            if (pick) {
                                const auto& blob = node.kids[extIdx].kids[fxIdx].data;
                                float sc[4] = { 1.f, 1.f, 1.f, 1.f };
                                readScale4(blob.data(), blob.size(), sc);
                                st.landscapeSingleLayer++;
                                st.landscapeSingleScale = sc[singleIdx];
                            }
                        }
                        if (!hasTex && pick) {
                            std::vector<RwNode> nodes; const auto& blob = node.kids[extIdx].kids[fxIdx].data;
                            if (parseChildren(blob.data() + pick->off, pick->len, nodes, 8) && nodes.size() == 1 && nodes[0].container) { extracted = std::move(nodes[0]); got = true; }
                            if (got && type == 10) {
                                // Клиент читает текстуры Generic со stripExt=1: имя режется по ПЕРВОЙ точке
                                for (auto& k : extracted.kids) if (k.id == rwSTRING && !k.container) {
                                    std::string nm((const char*)k.data.data(), strnlen((const char*)k.data.data(), k.data.size()));
                                    size_t dot = nm.find('.');
                                    if (dot != std::string::npos && dot > 0) {
                                        nm.resize(dot);
                                        size_t len = (nm.size() + 1 + 3) & ~(size_t)3; if (len < 4) len = 4;
                                        k.data.assign(len, 0); memcpy(k.data.data(), nm.data(), nm.size());
                                        st.texNamesFixed++;
                                    }
                                    break;
                                }
                            }
                        }
                    }
                    // Клиент: material->color = round(albedoColor * 255), по умолчанию (1,1,1,1) —
                    // для КАЖДОГО Generic-материала, есть текстура или нет. Struct-цвет образцов
                    // (149,149,149) клиентом игнорируется.
                    bool clientColorSet = false;
                    if (genOk && structIdx != SIZE_MAX && node.kids[structIdx].data.size() >= 8) {
                        float c[4] = { 1.f, 1.f, 1.f, 1.f };
                        genericVec4(gen, "albedoColor", c);
                        auto& sd = node.kids[structIdx].data;
                        for (int k = 0; k < 4; k++) {
                            float v = std::isfinite(c[k]) ? c[k] : 1.f;
                            v = v < 0.f ? 0.f : (v > 1.f ? 1.f : v);
                            sd[4 + k] = (uint8_t)(int)(v * 255.f + 0.5f);
                        }
                        clientColorSet = true;
                    }
                    float pbrRefl = -1.f;
                    if (type == 10) {
                        const auto& blob = node.kids[extIdx].kids[fxIdx].data;
                        float rv = 0.f;
                        if (matfx10Float(blob.data(), blob.size(), "reflection", rv) ||
                            matfx10Float(blob.data(), blob.size(), "reflectivity", rv) ||
                            matfx10Float(blob.data(), blob.size(), "envMapIntensity", rv)) {
                            if (std::isfinite(rv) && rv > 0.f) pbrRefl = std::min(rv, 1.f);
                        } else {
                            float met = 0.f, rough = 0.5f;
                            bool hasM = matfx10Float(blob.data(), blob.size(), "metallic", met);
                            matfx10Float(blob.data(), blob.size(), "roughness", rough);
                            if (hasM && std::isfinite(met) && met > 0.1f) {
                                float smooth = 1.f - std::max(0.f, std::min(1.f, std::isfinite(rough) ? rough : 0.5f));
                                pbrRefl = std::max(0.15f, std::min(1.f, met * 0.65f + smooth * 0.35f));
                            }
                        }
                    }
                    // v6.4.3: чанк matfx удаляем целиком. Раньше писали 4 байта «тип 0», но ридер RW (rpmatfx) после типа
                    // ВСЕГДА читает ещё 2 x u32 подэффектов -> перечитывал 8 байт из следующего чанка (Refl), поток
                    // сбивался, RpClumpStreamRead возвращал NULL и модель вечно перезапрашивалась (lf_kor_*_LOD2 и др.).
                    node.kids[extIdx].kids.erase(node.kids[extIdx].kids.begin() + fxIdx); st.matfxFixed++;
                    if (hasBrMat) {
                        node.kids[extIdx].kids.insert(node.kids[extIdx].kids.begin() + fxIdx, buildBrMatNode(brm));
                    }
                    if (structIdx != SIZE_MAX && node.kids[structIdx].data.size() >= 28 && pbrRefl > 0.f) {
                        auto& sd = node.kids[structIdx].data;
                        float curSpec = 0.f; memcpy(&curSpec, &sd[20], 4);
                        if (!(curSpec > 0.f) || curSpec > 1.f) memcpy(&sd[20], &pbrRefl, 4);
                    }
                    if (got) {
                        if (structIdx != SIZE_MAX && node.kids[structIdx].data.size() >= 16) wr32(&node.kids[structIdx].data[12], 1);   // isTextured
                        // у PBR/terrain-материалов BR цвет 0x00000000 и ambient/specular/diffuse = 0 (шейдер BR их не использует);
                        // в SA такой материал рисуется чёрным -> ставим белый и стандартные surface props
                        if (structIdx != SIZE_MAX && node.kids[structIdx].data.size() >= 28) {
                            auto& sd = node.kids[structIdx].data;
                            if (!clientColorSet && (rd32(&sd[4]) == 0 || sd[7] == 0)) wr32(&sd[4], 0xFFFFFFFF);
                            float amb, spec, dif; memcpy(&amb, &sd[16], 4); memcpy(&spec, &sd[20], 4); memcpy(&dif, &sd[24], 4);
                            if (!(amb > 0.f)) { amb = 1.f; memcpy(&sd[16], &amb, 4); } if (!(spec >= 0.f) || spec > 1.f) { spec = 0.f; memcpy(&sd[20], &spec, 4); } if (!(dif > 0.f)) { dif = 1.f; memcpy(&sd[24], &dif, 4); }
                        }
                        size_t at = structIdx == SIZE_MAX ? 0 : structIdx + 1;
                        node.kids.insert(node.kids.begin() + at, std::move(extracted)); st.matfxTexExtracted++;
                    }
}

#ifdef _MSC_VER
#pragma optimize("", on)
#endif

#ifdef _MSC_VER
__declspec(noinline)   // MSVC Release: оптимизатор падает (C1001, «Generating Code…») на fixTree
#pragma optimize("", off)
#endif
static inline void fixTree(RwNode& node, uint32_t parentId, RwFixStats& st) {
    st.chunks++;
    uint32_t ver = libidToVersion(node.libid);
    if (!st.srcVersion) st.srcVersion = ver;

    if (node.id == rwSTRUCT && parentId == rwGEOMETRY && !node.container) {
        size_t n = node.data.size();
        uint64_t withF = geometryStructSize(node.data.data(), n, true);
        uint64_t noF   = geometryStructSize(node.data.data(), n, false);
        if (withF == n) {
            // RW < 3.4 (III/VC): после 16-байтного заголовка идут ambient/specular/diffuse — в SA их нет
            node.data.erase(node.data.begin() + 16, node.data.begin() + 28);
            st.geomFixed++; st.geomWithFloats++;
        } else if (noF == n) {
            if (ver < 0x34000) st.geomFixed++;   // помечен старой версией, но раскладка уже новая
        } else {
            st.geomUnknown++;                    // не смогли распознать раскладку — не трогаем данные
        }
    }
    if (node.id == rwTEXTURE && node.container) {
        // BR ссылается на текстуры как "name.png" — в SA/TXD имена без расширения
        for (auto& k : node.kids) if (k.id == rwSTRING && !k.container) {
            std::string nm((const char*)k.data.data(), strnlen((const char*)k.data.data(), k.data.size()));
            bool changed = false;
            size_t dot = nm.find_last_of('.');
            if (dot != std::string::npos && dot > 0) {
                std::string ext = nm.substr(dot + 1); for (auto& c : ext) c = (char)tolower((unsigned char)c);
                if (ext == "png" || ext == "dds" || ext == "tga" || ext == "bmp" || ext == "jpg" || ext == "jpeg" || ext == "btx") { nm.resize(dot); changed = true; st.texNamesFixed++; }
            }
            // RW SA хранит имя в char[32]: длинные имена BR (до 40+ символов) обрезаем так же, как это делает наш TXD
            if (nm.size() > 31) { nm.resize(31); changed = true; st.longNames++; }
            if (changed) {
                size_t len = (nm.size() + 1 + 3) & ~(size_t)3; if (len < 4) len = 4;
                k.data.assign(len, 0); memcpy(k.data.data(), nm.data(), nm.size());
            }
            break;   // только первая строка (имя); вторая — маска
        }
    }
    if (node.id == rwMATERIAL && node.container) {
        // matfx в material extension:
        //  - типы 1..6 (env/bump/dual): внутри лежат вложенные rwTEXTURE со СТАРЫМ libid (у VC-моделей BR) —
        //    RwTextureStreamRead в SA принимает только версии 0x34000..0x36003, иначе чтение материала падает
        //    и вся модель отвергается (это причина с sunrise). Прогоняем вложенные текстуры через fixTree.
        //  - BR-тип 10 (PBR): RW SA его не знает -> модель отвергается (flowera). У таких материалов обычно НЕТ
        //    обычного rwTEXTURE — диффуз лежит только внутри блоба (diffuseTex/albedoTex): достаём его наружу,
        //    а сам эффект обнуляем.
        size_t extIdx = SIZE_MAX, structIdx = SIZE_MAX; bool hasTex = false;
        for (size_t i = 0; i < node.kids.size(); i++) { auto& k = node.kids[i]; if (k.id == rwEXTENSION && k.container) extIdx = i; else if (k.id == rwSTRUCT && !k.container) structIdx = i; else if (k.id == rwTEXTURE) hasTex = true; }
        if (extIdx != SIZE_MAX) {
            size_t fxIdx = SIZE_MAX;
            for (size_t j = 0; j < node.kids[extIdx].kids.size(); j++) { auto& f = node.kids[extIdx].kids[j]; if (f.id == rwMATFX && !f.container && f.data.size() >= 4) { fxIdx = j; break; } }
            if (fxIdx != SIZE_MAX) {
                std::vector<MatFxTex> texs; uint32_t type = matfxTextures(node.kids[extIdx].kids[fxIdx].data.data(), node.kids[extIdx].kids[fxIdx].data.size(), texs);
                if (type <= 6) fixMatFxBlob(node.kids[extIdx].kids[fxIdx].data, st);
                else convertBrMatFx(node, extIdx, structIdx, fxIdx, hasTex, type, texs, st);
            }
        }
    }
    if (node.container && node.id == rwGEOMETRY) {
        // v6.7: BinMesh, не согласованный с геометрией (число сплитов/индексов не сходится с размером чанка, материал сплита >=
        // numMaterials, индекс >= numVerts) — удаляем: без плагина RpGeometryStreamRead строит меши заново из треугольников.
        uint32_t geomFlags = 0, numVerts = 0, numMat = 0;
        for (auto& g : node.kids) if (g.id == rwSTRUCT && !g.container && g.data.size() >= 16) { geomFlags = rd32(g.data.data()); numVerts = rd32(g.data.data() + 8); break; }
        bool isNative = (geomFlags & 0x01000000) != 0;
        for (auto& g : node.kids) if (g.id == rwMATLIST && g.container && !g.kids.empty() && g.kids[0].id == rwSTRUCT && g.kids[0].data.size() >= 4) { numMat = rd32(g.kids[0].data.data()); break; }
        for (auto& g : node.kids) if (g.id == rwEXTENSION && g.container) for (size_t i = 0; i < g.kids.size();) {
            auto& e = g.kids[i]; bool bad = false;
            if (e.id == 0x50E && !e.container && !isNative) {
                const uint8_t* b = e.data.data(); size_t bn = e.data.size();
                if (bn < 12) bad = true;
                else {
                    uint32_t meshFlags = rd32(b), nSplit = rd32(b + 4), total = rd32(b + 8);
                    size_t o = 12; uint32_t sum = 0, emptySplits = 0;
                    for (uint32_t sI = 0; sI < nSplit && !bad; sI++) {
                        if (o + 8 > bn) { bad = true; break; }
                        uint32_t cnt = rd32(b + o), mi = rd32(b + o + 4); o += 8;
                        if ((numMat && mi >= numMat) || o + (size_t)cnt * 4 > bn) { bad = true; break; }
                        if (cnt == 0) emptySplits++;
                        if (numVerts) for (uint32_t k = 0; k < cnt; k++) if (rd32(b + o + (size_t)k * 4) >= numVerts) { bad = true; break; }
                        o += (size_t)cnt * 4; sum += cnt;
                    }
                    if (!bad && (o != bn || sum != total)) bad = true;
                    // Убираем пустые сплиты (cnt == 0) при непустом меше: GL3/SAStaticModel требуют непустых сплитов
                    if (!bad && emptySplits > 0 && total > 0 && emptySplits < nSplit) {
                        std::vector<uint8_t> compact;
                        compact.reserve(bn - (size_t)emptySplits * 8);
                        compact.resize(12);
                        wr32(&compact[0], meshFlags);
                        wr32(&compact[4], nSplit - emptySplits);
                        wr32(&compact[8], total);
                        size_t ro = 12;
                        for (uint32_t sI = 0; sI < nSplit; sI++) {
                            uint32_t cnt = rd32(b + ro);
                            size_t splitBytes = 8 + (size_t)cnt * 4;
                            if (cnt > 0)
                                compact.insert(compact.end(), b + ro, b + ro + splitBytes);
                            ro += splitBytes;
                        }
                        e.data.swap(compact);
                    }
                }
            }
            if (bad) { g.kids.erase(g.kids.begin() + i); st.binmeshDropped++; } else i++;
        }
        // Validate ExtraVertColors (0x0253F2F9) in Geometry extension: must have >= 4 bytes,
        // and when hasExtra != 0 must carry numVerts * 4 RGBA bytes.
        if (!isNative && numVerts > 0) {
            for (auto& g : node.kids) if (g.id == rwEXTENSION && g.container) for (size_t i = 0; i < g.kids.size();) {
                auto& e = g.kids[i];
                if (!e.container && e.id == rwEXTRAVERTCOL) {
                    bool badExtra = e.data.size() < 4;
                    if (!badExtra && rd32(e.data.data()) != 0 && e.data.size() < 4 + (size_t)numVerts * 4)
                        badExtra = true;
                    if (badExtra) { g.kids.erase(g.kids.begin() + i); st.fx2dDropped++; continue; }
                }
                i++;
            }
        }
    }
    if (node.container && node.id == rwEXTENSION) {
        // BR-модели содержат 2dfx (0x0253F2F8) с count=0xFFFFFFFF и мусором: ридер SA (Rwt2dEffectPluginDataChunkReadCallBack)
        // верит count -> Malloc/чтение мусора -> RpClumpStreamRead падает -> модель бесконечно перезапрашивается.
        // ExtraVertColors (0x0253F2F9) сохраняем, отбрасывая только заведомо битые (< 4 байт).
        for (size_t i = 0; i < node.kids.size();) {
            if (!node.kids[i].container && node.kids[i].id == rw2DFX && !valid2dfx(node.kids[i].data)) { node.kids.erase(node.kids.begin() + i); st.fx2dDropped++; }
            else if (!node.kids[i].container && node.kids[i].id == rwEXTRAVERTCOL && node.kids[i].data.size() < 4) { node.kids.erase(node.kids.begin() + i); st.fx2dDropped++; }
            else i++;
        }
    }
    if (node.libid != SA_LIBID) { node.libid = SA_LIBID; st.versionsChanged++; }
    int terrainBefore = st.terrain, singleBefore = st.landscapeSingleLayer; size_t recipesBefore = st.recipes.size();
    if (node.container) for (auto& k : node.kids) fixTree(k, node.id, st);
    // v6.9: у части ландшафтных чанков BR (LND_uznii_a17 и др.) геометрия БЕЗ UV или со схлопнутым каналом UV0:
    // шейдер BR берёт координаты слоёв из мировых XY (Vertex.xy/5). В SA такой меш рисуется одним пикселем.
    // Заполняем XY-планарную UV (0..1 для масочного террейна и world/5м для одиночного landscapeMap*-слоя).
    const bool hasMaskedTerrain = (st.terrain > terrainBefore);
    const bool hasSingleLayerTerrain = (!hasMaskedTerrain && st.landscapeSingleLayer > singleBefore);
    if (node.container && node.id == rwGEOMETRY && (hasMaskedTerrain || hasSingleLayerTerrain)) {
        for (auto& g : node.kids) if (g.id == rwSTRUCT && !g.container && g.data.size() >= 16) {
            auto& d = g.data; size_t n = d.size();
            uint32_t flags = rd32(d.data()), numTris = rd32(d.data() + 4), numVerts = rd32(d.data() + 8), numMorph = rd32(d.data() + 12);
            uint32_t numTex = (flags >> 16) & 0xFF; if (numTex == 0) numTex = (flags & 0x04 ? 1 : 0) + (flags & 0x80 ? 2 : 0);
            if ((flags & 0x01000000) || !numVerts || !numMorph || geometryStructSize(d.data(), n, false) != n) break;
            size_t off = 16; if (flags & 0x08) off += (size_t)numVerts * 4;
            size_t triOff = off + (size_t)numTex * numVerts * 8, vOff = triOff + (size_t)numTris * 8 + 24;
            if (rd32(d.data() + vOff - 8) == 0 || vOff + (size_t)numVerts * 12 > n) break;   // нет вершин в morph target 0
            float mn[2] = { 1e30f, 1e30f }, mx[2] = { -1e30f, -1e30f };
            for (uint32_t i = 0; i < numVerts; i++) {
                float v[3]; memcpy(v, d.data() + vOff + (size_t)i * 12, 12);
                if (!std::isfinite(v[0]) || !std::isfinite(v[1])) continue;
                mn[0] = std::min(mn[0], v[0]); mx[0] = std::max(mx[0], v[0]);
                mn[1] = std::min(mn[1], v[1]); mx[1] = std::max(mx[1], v[1]);
            }
            if (mn[0] > mx[0] || mn[1] > mx[1]) break;
            float ex = std::max(mx[0] - mn[0], 1e-3f), ey = std::max(mx[1] - mn[1], 1e-3f);
            if (hasMaskedTerrain) {
                for (size_t ri = recipesBefore; ri < st.recipes.size(); ri++) {
                    st.recipes[ri].extentX = ex;
                    st.recipes[ri].extentY = ey;
                    st.recipes[ri].extent = std::max(ex, ey);
                }
            }
            bool uvValid = false;
            if (numTex > 0) {
                uvValid = true;
                float uMin = 1e30f, uMax = -1e30f, vMin = 1e30f, vMax = -1e30f;
                for (uint32_t i = 0; i < numVerts; i++) {
                    float uv[2]; memcpy(uv, d.data() + off + (size_t)i * 8, 8);
                    if (!std::isfinite(uv[0]) || !std::isfinite(uv[1]) ||
                        std::fabs(uv[0]) > 1e5f || std::fabs(uv[1]) > 1e5f) {
                        uvValid = false; break;
                    }
                    uMin = std::min(uMin, uv[0]); uMax = std::max(uMax, uv[0]);
                    vMin = std::min(vMin, uv[1]); vMax = std::max(vMax, uv[1]);
                }
                if (uvValid && (ex > 0.05f || ey > 0.05f) &&
                    (uMax - uMin) < 1.0e-4f && (vMax - vMin) < 1.0e-4f)
                    uvValid = false;
            }
            if (uvValid) break;
            std::vector<uint8_t> uv((size_t)numVerts * 8);
            const float tileInv = 0.2f * st.landscapeSingleScale;
            for (uint32_t i = 0; i < numVerts; i++) {
                float v[3]; memcpy(v, d.data() + vOff + (size_t)i * 12, 12);
                float x = std::isfinite(v[0]) ? v[0] : mn[0];
                float y = std::isfinite(v[1]) ? v[1] : mn[1];
                float u = hasMaskedTerrain ? ((x - mn[0]) / ex) : ((x - mn[0]) * tileInv);
                float t = hasMaskedTerrain ? (1.f - (y - mn[1]) / ey) : (-(y - mn[1]) * tileInv);
                memcpy(&uv[(size_t)i * 8], &u, 4); memcpy(&uv[(size_t)i * 8 + 4], &t, 4);
            }
            if (numTex > 0) {
                memcpy(d.data() + off, uv.data(), uv.size());
            } else {
                d.insert(d.begin() + triOff, uv.begin(), uv.end());
                flags = (flags & ~0x00FF0000u) | 0x00010000u | 0x04u; wr32(&d[0], flags);
            }
            st.planarUv++; break;
        }
    }
}


#ifdef _MSC_VER
#pragma optimize("", on)
#endif

// ---------------------------------------------------------------------------
// v6.7: восстановление дерева по СХЕМЕ RpClump, когда размеры чанков врут.
//   В BR встречаются модели, где у одного Material size=52 вместо 140, у MaterialList size=10000 (константа),
//   у Extension геометрии — размер с потолка. Обычный разбор «по размерам» тогда рассыпается (2-я текстура
//   вылезает за материал, потом 2dfx/тела читаются как чанки id=0x5D000004 и т.п.). Но структура известна:
//   Clump{Struct, FrameList{Struct, Ext*N}, GeomList{Struct, Geometry{Struct, MatList{Struct, Material{Struct, [Texture{Struct,String,String,Ext}], Ext}*M}, Ext}*G}, Atomic{Struct, Ext}*A, Ext}
//   Идём по этой схеме, размеры листьев берём из их заголовков (они верны), а размеры контейнеров пересчитываем.
//   Extension читается как список leaf-плагинов до первого «структурного» id / чужого libid / выхода за лимит.
// ---------------------------------------------------------------------------
struct SchemaCtx { const uint8_t* d; size_t n; int fixes; bool fail; };
static inline bool schHdr(SchemaCtx& c, size_t o, uint32_t& id, uint32_t& sz, uint32_t& lib) {
    if (o + 12 > c.n) return false; id = rd32(c.d + o); sz = rd32(c.d + o + 4); lib = rd32(c.d + o + 8); return true;
}
static inline bool schLeaf(SchemaCtx& c, size_t& o, uint32_t expect, RwNode& out) {
    uint32_t id, sz, lib; if (!schHdr(c, o, id, sz, lib) || id != expect) return false;
    // BR (детали тюнинга): в размере Struct старший байт занят мусором/флагом (0x0100000C вместо 12)
    if (sz > c.n - o - 12 && (sz & 0xFF000000) && (sz & 0x00FFFFFF) <= c.n - o - 12) { sz &= 0x00FFFFFF; c.fixes++; }
    if (sz > c.n - o - 12) return false;
    out.id = id; out.libid = lib; out.container = false; out.data.assign(c.d + o + 12, c.d + o + 12 + sz); o += 12 + sz; return true;
}
static inline bool schIsStructural(uint32_t id) {
    switch (id) { case rwSTRUCT: case rwSTRING: case rwEXTENSION: case rwTEXTURE: case rwMATERIAL: case rwMATLIST: case rwFRAMELIST:
                  case rwGEOMETRY: case rwCLUMP: case rwATOMIC: case rwGEOMLIST: case rwLIGHT: case rwCAMERA: case rwUVANIMDICT: return true; default: return false; }
}
static inline bool schExtension(SchemaCtx& c, size_t& o, RwNode& out) {
    uint32_t id, sz, lib; if (!schHdr(c, o, id, sz, lib) || id != rwEXTENSION) return false;
    out.id = rwEXTENSION; out.libid = lib; out.container = true; out.kids.clear();
    size_t p = o + 12, declared = o + 12 + (size_t)sz;
    auto plausibleNext = [&](size_t q) { if (q == c.n) return true; uint32_t ni, ns, nl; if (!schHdr(c, q, ni, ns, nl)) return false; return nl == lib && ni != 0 && ns <= c.n - q - 12; };
    for (;;) {
        uint32_t ci, cs, cl; if (!schHdr(c, p, ci, cs, cl)) break;
        if (schIsStructural(ci) || cl != lib || (ci == 0 && cs == 0) || cs > c.n - p - 12) break;
        if (ci == 0x50E && cs >= 12 && !plausibleNext(p + 12 + cs)) {
            // BinMesh с неверным размером: длину берём по содержимому (сплиты {count, material, idx[count]})
            size_t b = p + 12, q = 12, lim = c.n - b; uint32_t got = 0;
            while (q + 8 <= lim) { uint32_t n = rd32(c.d + b + q), m = rd32(c.d + b + q + 4); if (m > 65535 || n > 16777216 || q + 8 + (size_t)n * 4 > lim) break; q += 8 + (size_t)n * 4; got++; if (plausibleNext(b + q)) break; }
            if (got && plausibleNext(b + q)) { cs = (uint32_t)q; c.fixes++; }
        }
        RwNode k; k.id = ci; k.libid = cl; k.container = false; k.data.assign(c.d + p + 12, c.d + p + 12 + cs); out.kids.push_back(std::move(k)); p += 12 + cs;
    }
    if (p != declared) c.fixes++;
    o = p; return true;
}
static inline bool schTexture(SchemaCtx& c, size_t& o, RwNode& out) {
    uint32_t id, sz, lib; if (!schHdr(c, o, id, sz, lib) || id != rwTEXTURE) return false;
    out.id = rwTEXTURE; out.libid = lib; out.container = true; out.kids.resize(4);
    size_t p = o + 12;
    if (!schLeaf(c, p, rwSTRUCT, out.kids[0]) || !schLeaf(c, p, rwSTRING, out.kids[1]) || !schLeaf(c, p, rwSTRING, out.kids[2]) || !schExtension(c, p, out.kids[3])) return false;
    if (p != o + 12 + (size_t)sz) c.fixes++;
    o = p; return true;
}
static inline bool schMaterial(SchemaCtx& c, size_t& o, RwNode& out) {
    uint32_t id, sz, lib; if (!schHdr(c, o, id, sz, lib) || id != rwMATERIAL) return false;
    out.id = rwMATERIAL; out.libid = lib; out.container = true; out.kids.clear();
    size_t p = o + 12; RwNode k;
    if (!schLeaf(c, p, rwSTRUCT, k) || k.data.size() < 12) return false;
    bool textured = rd32(k.data.data() + 12) != 0; out.kids.push_back(std::move(k));   // RpMaterial struct: flags, color, unused, isTextured, ...
    if (textured) { RwNode t; if (!schTexture(c, p, t)) return false; out.kids.push_back(std::move(t)); }
    RwNode e; if (!schExtension(c, p, e)) return false; out.kids.push_back(std::move(e));
    if (p != o + 12 + (size_t)sz) c.fixes++;
    o = p; return true;
}
static inline bool schGeometry(SchemaCtx& c, size_t& o, RwNode& out) {
    uint32_t id, sz, lib; if (!schHdr(c, o, id, sz, lib) || id != rwGEOMETRY) return false;
    out.id = rwGEOMETRY; out.libid = lib; out.container = true; out.kids.clear();
    size_t p = o + 12; RwNode k;
    if (!schLeaf(c, p, rwSTRUCT, k)) return false; out.kids.push_back(std::move(k));
    // MaterialList
    uint32_t mid, msz, mlib; if (!schHdr(c, p, mid, msz, mlib) || mid != rwMATLIST) return false;
    RwNode ml; ml.id = rwMATLIST; ml.libid = mlib; ml.container = true; size_t q = p + 12; RwNode ms;
    if (!schLeaf(c, q, rwSTRUCT, ms) || ms.data.size() < 4) return false;
    uint32_t nm = rd32(ms.data.data()); if (nm > 4096) return false; ml.kids.push_back(std::move(ms));
    for (uint32_t i = 0; i < nm; i++) { RwNode m; if (!schMaterial(c, q, m)) return false; ml.kids.push_back(std::move(m)); }
    if (q != p + 12 + (size_t)msz) c.fixes++;
    p = q; out.kids.push_back(std::move(ml));
    RwNode e; if (!schExtension(c, p, e)) return false; out.kids.push_back(std::move(e));
    if (p != o + 12 + (size_t)sz) c.fixes++;
    o = p; return true;
}
static inline bool schClump(SchemaCtx& c, size_t& o, RwNode& out) {
    uint32_t id, sz, lib; if (!schHdr(c, o, id, sz, lib) || id != rwCLUMP) return false;
    out.id = rwCLUMP; out.libid = lib; out.container = true; out.kids.clear();
    size_t p = o + 12; RwNode k;
    if (!schLeaf(c, p, rwSTRUCT, k) || k.data.size() < 4) return false;
    uint32_t nAtomics = rd32(k.data.data()); if (nAtomics > 4096) return false; out.kids.push_back(std::move(k));
    // FrameList
    { uint32_t fid, fsz, flib; if (!schHdr(c, p, fid, fsz, flib) || fid != rwFRAMELIST) return false;
      RwNode fl; fl.id = rwFRAMELIST; fl.libid = flib; fl.container = true; size_t q = p + 12; RwNode fs;
      if (!schLeaf(c, q, rwSTRUCT, fs) || fs.data.size() < 4) return false;
      uint32_t nf = rd32(fs.data.data()); if (nf > 4096) return false; fl.kids.push_back(std::move(fs));
      for (uint32_t i = 0; i < nf; i++) { RwNode e; if (!schExtension(c, q, e)) return false; fl.kids.push_back(std::move(e)); }
      if (q != p + 12 + (size_t)fsz) c.fixes++;
      p = q; out.kids.push_back(std::move(fl)); }
    // GeometryList
    { uint32_t gid, gsz, glib; if (!schHdr(c, p, gid, gsz, glib) || gid != rwGEOMLIST) return false;
      RwNode gl; gl.id = rwGEOMLIST; gl.libid = glib; gl.container = true; size_t q = p + 12; RwNode gs;
      if (!schLeaf(c, q, rwSTRUCT, gs) || gs.data.size() < 4) return false;
      uint32_t ng = rd32(gs.data.data()); if (ng > 4096) return false; gl.kids.push_back(std::move(gs));
      for (uint32_t i = 0; i < ng; i++) { RwNode g; if (!schGeometry(c, q, g)) return false; gl.kids.push_back(std::move(g)); }
      if (q != p + 12 + (size_t)gsz) c.fixes++;
      p = q; out.kids.push_back(std::move(gl)); }
    for (uint32_t i = 0; i < nAtomics; i++) {
        uint32_t aid, asz, alib; if (!schHdr(c, p, aid, asz, alib) || aid != rwATOMIC) return false;
        RwNode a; a.id = rwATOMIC; a.libid = alib; a.container = true; size_t q = p + 12; RwNode as, ae;
        if (!schLeaf(c, q, rwSTRUCT, as) || !schExtension(c, q, ae)) return false;
        a.kids.push_back(std::move(as)); a.kids.push_back(std::move(ae));
        if (q != p + 12 + (size_t)asz) c.fixes++;
        p = q; out.kids.push_back(std::move(a));
    }
    // lights / cameras (редко) — как есть, если размер сходится
    for (;;) { uint32_t xid, xsz, xlib; if (!schHdr(c, p, xid, xsz, xlib) || (xid != rwLIGHT && xid != rwCAMERA) || xsz > c.n - p - 12) break;
               RwNode x; x.id = xid; x.libid = xlib; x.container = false; x.data.assign(c.d + p + 12, c.d + p + 12 + xsz); out.kids.push_back(std::move(x)); p += 12 + xsz; }
    { RwNode e; if (!schExtension(c, p, e)) return false; out.kids.push_back(std::move(e)); }
    if (p != o + 12 + (size_t)sz) c.fixes++;
    o = p; return true;
}
// Есть ли в дереве структурный контейнер, который не удалось разобрать как контейнер (признак вранья в размерах)?
static inline bool rwTreeDamaged(const std::vector<RwNode>& nodes) {
    for (auto& n : nodes) {
        if (!n.container) { switch (n.id) { case rwCLUMP: case rwFRAMELIST: case rwGEOMLIST: case rwGEOMETRY: case rwMATLIST: case rwMATERIAL: case rwATOMIC: case rwTEXTURE: if (n.data.size() >= 12) return true; default: break; } }
        else if (rwTreeDamaged(n.kids)) return true;
    }
    return false;
}
// Пересборка потока по схеме. true — получилось (buf заменён на корректный поток), fixes — сколько размеров исправлено.
static inline bool rebuildClumpBySchema(std::vector<uint8_t>& buf, int& fixes) {
    if (buf.size() < 12) return false;
    SchemaCtx c{ buf.data(), buf.size(), 0, false }; size_t o = 0; std::vector<RwNode> roots;
    // необязательный UVAnimDict впереди — только если его размер сходится
    if (rd32(buf.data()) == rwUVANIMDICT) { uint32_t sz = rd32(buf.data() + 4); if ((uint64_t)sz + 12 > buf.size()) return false;
        RwNode u; if (!parseChildren(buf.data(), sz + 12, roots, 0) || roots.size() != 1) return false; o = sz + 12; }
    RwNode cl; if (!schClump(c, o, cl)) return false;
    roots.push_back(std::move(cl));
    std::vector<uint8_t> out; out.reserve(buf.size()); for (auto& r : roots) writeNode(r, out);
    fixes = c.fixes; buf.swap(out); return true;
}

// Нормализует DFF-поток в формат SA. Возвращает false, если это не валидный RW-поток (буфер не тронут).
static inline bool normalizeDffToSA(std::vector<uint8_t>& buf, RwFixStats& st) {
    if (buf.size() < 12) return false;
    uint32_t first = rd32(&buf[0]);
    if (first != rwCLUMP && first != rwUVANIMDICT) return false;
    std::vector<RwNode> roots;
    auto parseAll = [&](std::vector<RwNode>& r) -> bool {
        if (parseChildren(buf.data(), buf.size(), r, 0) && !(r.size() == 1 && !r[0].container)) return true;
        r.clear(); return false;
    };
    bool ok = parseAll(roots);
    // v6.7: не разобралось, или разобралось, но контейнер (Geometry/MaterialList/...) остался «листом» — размеры чанков врут;
    // пересобираем дерево по схеме RpClump (см. rebuildClumpBySchema). Если схема не подошла — идём старым путём.
    if (!ok || rwTreeDamaged(roots)) {
        std::vector<uint8_t> copy = buf; int fx = 0;
        if (rebuildClumpBySchema(copy, fx)) {
            std::vector<RwNode> r2;
            if (parseChildren(copy.data(), copy.size(), r2, 0) && !r2.empty() && !(r2.size() == 1 && !r2[0].container) && !rwTreeDamaged(r2)) { buf.swap(copy); roots.swap(r2); ok = true; st.schemaFixes = fx; }
        }
    }
    if (!ok) {
        // терпимый режим
        g_rwLenient = true; g_rwLenientFixes = 0;
        ok = parseAll(roots);
        g_rwLenient = false;
        if (ok) st.lenientFixes = g_rwLenientFixes;
    }
    if (!ok) {
        roots.clear();
        uint32_t sz = rd32(&buf[4]);
        if ((uint64_t)sz + 12 <= buf.size()) {
            // после clump лежит мусор/паддинг — ровно один корневой чанк
            if (!parseChildren(buf.data(), sz + 12, roots, 0)) roots.clear();
        }
        if (roots.empty()) {
            // размер корневого чанка неверен (встречается в BR) — разбираем детей по фактическому размеру
            RwNode root; root.id = first; root.libid = rd32(&buf[8]); root.container = true;
            bool k = parseChildren(buf.data() + 12, buf.size() - 12, root.kids, 1);
            if (!k) { root.kids.clear(); g_rwLenient = true; g_rwLenientFixes = 0; k = parseChildren(buf.data() + 12, buf.size() - 12, root.kids, 1); g_rwLenient = false; if (k) st.lenientFixes = g_rwLenientFixes; }
            if (!k || root.kids.empty()) return false;
            st.rootSizeFixed = 1;
            roots.push_back(std::move(root));
        }
    }
    // корень разобран как лист (дети не парсятся) — считаем неудачей, чтобы вызывающий увидел проблему
    if (roots.size() == 1 && !roots[0].container) return false;
    for (auto& r : roots) fixTree(r, 0, st);
    std::vector<uint8_t> out; out.reserve(buf.size());
    for (auto& r : roots) writeNode(r, out);
    buf.swap(out);
    return true;
}

// Нормализация прямо в игровом буфере (результат всегда <= исходного размера).
static inline bool normalizeDffInplace(uint8_t* buf, uint32_t& len, RwFixStats& st) {
    std::vector<uint8_t> v(buf, buf + len);
    if (!normalizeDffToSA(v, st)) return false;
    if (v.size() > len) return false;   // не должно случиться
    memcpy(buf, v.data(), v.size());
    if (v.size() < len) memset(buf + v.size(), 0, len - v.size());
    len = (uint32_t)v.size();
    return true;
}

// Нативное чтение .mod: расшифровка и починка структуры прямо в буфере файла.
// Отдельного .dff не создаётся: буфер после вызова и есть поток, который отдаётся
// движку (RW-чанк за чанком, в RAM, без файлов на диске). false = файл не понятен.
static inline bool understandModInplace(std::vector<uint8_t>& mod, RwFixStats& st, std::string& err, bool saFormat = true) {
    err.clear();
    if (!isMod(mod.data(), mod.size())) { err = "not a .mod file (bad magic)"; return false; }
    int variant = detectModKeyVariant(mod.data(), (uint32_t)mod.size());
    if (variant == -1) { err = "decrypted data is not a RW stream with any known key (" + modDiag(mod.data(), (uint32_t)mod.size()) + ")"; return false; }
    std::string warn;
    uint32_t len = decryptModInplace(mod.data(), (uint32_t)mod.size(), &warn, variant);
    if (!len) { err = "not a .mod file (bad magic)"; return false; }
    if (variant == -2) warn += (warn.empty() ? "" : "; ") + std::string("payload is not encrypted");
    else if (variant != 0) { char t[64]; snprintf(t, sizeof t, "%skey variant %d", warn.empty() ? "" : "; ", variant); warn += t; }
    if (!warn.empty()) err = "warning: " + warn;
    mod.resize(len);
    if (mod.size() < 12 || (rd32(&mod[0]) != rwCLUMP && rd32(&mod[0]) != rwUVANIMDICT)) { err = "decrypted data is not a CLUMP"; return false; }
    if (saFormat) {
        if (!normalizeDffToSA(mod, st)) {
            // не смогли разобрать дерево — оставляем как есть, но чиним размер корневого чанка
            uint32_t sz = (uint32_t)mod.size() - 12; wr32(&mod[4], sz);
            std::string d = rwTreeDiag(mod.data(), mod.size());
            err = (err.empty() ? "" : err + "; ") + "warning: RW tree parse failed (" + (d.empty() ? "unknown" : d) + "), written as-is";
        } else {
            if (st.rootSizeFixed) err = (err.empty() ? "" : err + "; ") + "root chunk size fixed";
            if (st.lenientFixes) { char t[64]; snprintf(t, sizeof t, "%d chunk size(s) clamped", st.lenientFixes); err = (err.empty() ? "" : err + "; ") + t; }
            if (st.binmeshDropped) { char t[96]; snprintf(t, sizeof t, "%d inconsistent BinMesh chunk(s) dropped (RW rebuilds meshes)", st.binmeshDropped); err = (err.empty() ? "" : err + "; ") + t; }
            if (st.schemaFixes) { char t[96]; snprintf(t, sizeof t, "tree rebuilt by schema: %d chunk size(s) corrected", st.schemaFixes); err = (err.empty() ? "" : err + "; ") + t; }
        }
    } else {
        uint32_t sz = (uint32_t)mod.size() - 12; wr32(&mod[4], sz);
    }
    return true;
}

// Совместимая обёртка для brconv/стенда: та же нативная читка, но на копии.
static inline std::vector<uint8_t> convertModToDff(const std::vector<uint8_t>& mod, RwFixStats& st, std::string& err, bool saFormat = true) {
    std::vector<uint8_t> buf = mod;
    if (!understandModInplace(buf, st, err, saFormat)) return {};
    return buf;
}

// ---------------------------------------------------------------------------
// .cls -> .col   (коллизии Black Russia)
//   Файл .cls = последовательность блоков  fourcc | u32 size | name[22] | u16 modelId | body
//   CLST: тело как COL3 SA, НО bounds записаны в порядке sphere(center xyz, radius), box(min, max);
//         в COL3 SA порядок box(min,max), sphere(center,radius) -> надо переставить, иначе SA
//         получает bbox с max<min (объекты не рисуются / коллизия не работает).
//   CLSF: bounds уже в порядке COL3, тело в формате COL1 (float-вершины, u32-индексы граней):
//         u32 nSpheres, {TSphere V1}..., u32 nLines, ..., u32 nBoxes, {TBox}..., u32 nVerts, {xyz f32}...,
//         u32 nFaces, {u32 a,b,c, surface}...  -> переупаковываем в COL3 (compressed verts, u16 faces).
//   COL3/COLL/COL2 блоки (если встретятся) копируются как есть.
// ---------------------------------------------------------------------------
static inline uint32_t clsFourcc(const uint8_t* p) { return rd32(p); }
static const uint32_t FCC_CLST = 0x54534C43, FCC_CLSF = 0x46534C43, FCC_COL3 = 0x334C4F43, FCC_COL2 = 0x324C4F43, FCC_COLL = 0x4C4C4F43, FCC_BOLL = 0x4C4C4F42;
static inline bool isClsBlockFourcc(uint32_t f) { return f == FCC_CLST || f == FCC_CLSF || f == FCC_COL3 || f == FCC_COL2 || f == FCC_COLL || f == FCC_BOLL; }
static inline bool isClsFile(const uint8_t* p, size_t n) { return n >= 8 && (clsFourcc(p) == FCC_CLST || clsFourcc(p) == FCC_CLSF || clsFourcc(p) == FCC_BOLL); }

struct ClsStats { int blocks = 0, clst = 0, clsf = 0, passthru = 0, bad = 0, matFixed = 0; };

// bounds: CLST -> COL3 (40 байт по смещению 32 от начала блока). Возвращает false, если после перестановки bbox всё равно невалиден.
static inline void clsSwapBounds(uint8_t* b) {   // b -> 40 байт bounds
    uint8_t sph[16], box[24];
    memcpy(sph, b, 16); memcpy(box, b + 16, 24);
    memcpy(b, box, 24); memcpy(b + 24, sph, 16);
}
static inline void clsPad4(std::vector<uint8_t>& b) { while (b.size() % 4) b.push_back(0); wr32(&b[4], (uint32_t)(b.size() - 8)); }

// CLSF (COL1-тело) -> COL3 блок
static inline bool clsfToCol3(const uint8_t* blk, size_t n, std::vector<uint8_t>& out) {
    if (n < 72) return false;
    const uint8_t* body = blk + 72; size_t bn = n - 72, off = 0;
    auto need = [&](size_t k) { return off + k <= bn; };
    if (!need(4)) return false; uint32_t nS = rd32(body + off); off += 4;
    const uint8_t* sph = body + off; if (!need((size_t)nS * 20)) return false; off += (size_t)nS * 20;
    if (!need(4)) return false; uint32_t nL = rd32(body + off); off += 4; if (!need((size_t)nL * 24)) return false; off += (size_t)nL * 24;
    if (!need(4)) return false; uint32_t nB = rd32(body + off); off += 4;
    const uint8_t* box = body + off; if (!need((size_t)nB * 28)) return false; off += (size_t)nB * 28;
    if (!need(4)) return false; uint32_t nV = rd32(body + off); off += 4;
    const uint8_t* vtx = body + off; if (!need((size_t)nV * 12)) return false; off += (size_t)nV * 12;
    if (!need(4)) return false; uint32_t nF = rd32(body + off); off += 4;
    const uint8_t* fac = body + off; if (!need((size_t)nF * 16)) return false;
    if (nV > 65535 || nF > 65535 || nS > 65535 || nB > 65535) return false;

    out.assign(blk, blk + 72);                         // fourcc, size, name, id, bounds (уже в порядке COL3)
    memcpy(&out[0], "COL3", 4);
    // V3 header: u16 nS, u16 nB, u16 nF, u8 nL, u8 pad, u32 flags, u32 offS, offB, offL, offV, offF, offPlanes, u32 nShdwF, offShdwV, offShdwF
    size_t h = out.size(); out.resize(h + 48, 0);   // V3 header без bounds = 48 байт -> данные с +120 (offset 116 + 4)
    uint32_t flags = (nS || nB || nF) ? 2 : 0;
    uint32_t cur = 116;                                // смещения в COL2/3 = позиция в блоке - 4 (от конца fourcc)
    uint32_t offS = 0, offB = 0, offV = 0, offF = 0;
    if (nS) { offS = cur; cur += nS * 20; }
    if (nB) { offB = cur; cur += nB * 28; }
    if (nV) { offV = cur; cur += nV * 6; }
    if (nF) { offF = cur; cur += nF * 8; }
    uint8_t* H = &out[h];
    H[0] = nS & 255; H[1] = nS >> 8; H[2] = nB & 255; H[3] = nB >> 8; H[4] = nF & 255; H[5] = nF >> 8; H[6] = 0; H[7] = 0;
    wr32(H + 8, flags); wr32(H + 12, offS); wr32(H + 16, offB); wr32(H + 20, 0); wr32(H + 24, offV); wr32(H + 28, offF); wr32(H + 32, 0);
    // spheres: V1 = radius, center, surface -> V2 = center, radius, surface
    for (uint32_t i = 0; i < nS; i++) { const uint8_t* s = sph + i * 20; out.insert(out.end(), s + 4, s + 16); out.insert(out.end(), s, s + 4); out.insert(out.end(), s + 16, s + 20); }
    for (uint32_t i = 0; i < nB; i++) { const uint8_t* s = box + i * 28; out.insert(out.end(), s, s + 28); }
    for (uint32_t i = 0; i < nV; i++) {
        for (int k = 0; k < 3; k++) { float f; memcpy(&f, vtx + i * 12 + k * 4, 4); float q = f * 128.f; if (q > 32767.f) q = 32767.f; if (q < -32768.f) q = -32768.f; int16_t v = (int16_t)(q < 0 ? q - 0.5f : q + 0.5f); out.push_back((uint8_t)(v & 255)); out.push_back((uint8_t)((uint16_t)v >> 8)); }
    }
    if (nV & 1) { out.push_back(0); out.push_back(0); }   // как в SA: вершины выровнены на 4
    if (nF && (nV & 1)) { wr32(out.data() + h + 28, offF + 2); }   // out мог переехать после insert/push_back — адрес берём заново
    for (uint32_t i = 0; i < nF; i++) {
        const uint8_t* f = fac + i * 16; uint32_t a = rd32(f), b = rd32(f + 4), c = rd32(f + 8);
        if (a >= nV || b >= nV || c >= nV) return false;
        uint16_t t[3] = { (uint16_t)a, (uint16_t)b, (uint16_t)c };
        out.insert(out.end(), (uint8_t*)t, (uint8_t*)t + 6); out.push_back(f[12]); out.push_back(f[15]);   // material, light
    }
    clsPad4(out);
    return true;
}

// SA surface ID (0..178, plus BR 255) -> VC surface ID (0..34).
static inline uint8_t saSurfaceToVc(uint8_t s) {
    if (s <= 34) return s;
    if (s == 255) return 1; // BR default road/tarmac
    // SA grass / vegetation / meadow / crops
    if ((s >= 9 && s <= 25) || s == 80 || s == 81 || s == 83 || (s >= 115 && s <= 125) || s == 141 || s == 146 || s == 147 || s == 153)
        return 2; // SURFACE_GRASS
    // SA dirt / mud / forest / earth
    if ((s >= 26 && s <= 27) || s == 35 || s == 40 || s == 41 || (s >= 84 && s <= 89) || (s >= 96 && s <= 100) || (s >= 126 && s <= 139))
        return 3; // SURFACE_MUD_DRY
    // SA sand / beach
    if ((s >= 28 && s <= 33) || s == 74 || s == 75 || s == 82 || s == 90 || s == 131 || s == 157)
        return 19; // SURFACE_SAND
    // SA gravel / rubble / rock / cliff
    if (s == 34 || s == 36 || s == 37 || (s >= 76 && s <= 79) || s == 85 || s == 101 || s == 140)
        return 17; // SURFACE_GRAVEL
    // SA wood
    if ((s >= 42 && s <= 44) || s == 72 || s == 73 || s == 143 || s == 144 || s == 172 || s == 173 || s == 174)
        return 24; // SURFACE_WOOD_SOLID
    // SA glass
    if (s >= 45 && s <= 47)
        return 7; // SURFACE_GLASS
    // SA metal / fences / poles / containers / railings
    if ((s >= 50 && s <= 68) || s == 71 || s == 142 || (s >= 162 && s <= 168) || s == 171)
        return 16; // SURFACE_METAL_CHAIN_FENCE
    // SA water
    if (s == 38 || s == 39)
        return 20; // SURFACE_WATER
    // SA concrete / tiles / pavement / asphalt
    if (s == 4 || s == 5 || s == 7 || s == 8 || s == 70 || s == 102 || s == 108 || s == 127 || s == 145)
        return 5; // SURFACE_PAVEMENT
    return 0; // SURFACE_DEFAULT
}

// Пост-обработка COL3-блока (после clsBlockToCol): материалы поверхностей > 178 (у BR массово 255) в SA читают мусор
// за таблицей g_surfaceInfos -> странная физика/«дырки». Заменяем на валидные поверхности. Возвращает число исправленных граней.
static inline int fixColBlockMaterials(uint8_t* blk, size_t n) {
    if (n < 120 || rd32(blk) != FCC_COL3) return 0;
    uint32_t nS = blk[72] | (blk[73] << 8), nB = blk[74] | (blk[75] << 8), nF = blk[76] | (blk[77] << 8);
    uint32_t offS = rd32(blk + 84), offB = rd32(blk + 88), offF = rd32(blk + 100);
    int fixed = 0;
    if (nF && offF && (size_t)offF + 4 + (size_t)nF * 8 <= n) for (uint32_t i = 0; i < nF; i++) { uint8_t* m = blk + 4 + offF + (size_t)i * 8 + 6; if (*m > 34) { *m = saSurfaceToVc(*m); fixed++; } }
    if (nS && offS && (size_t)offS + 4 + (size_t)nS * 20 <= n) for (uint32_t i = 0; i < nS; i++) { uint8_t* m = blk + 4 + offS + (size_t)i * 20 + 16; if (*m > 34) { *m = saSurfaceToVc(*m); fixed++; } }
    if (nB && offB && (size_t)offB + 4 + (size_t)nB * 28 <= n) for (uint32_t i = 0; i < nB; i++) { uint8_t* m = blk + 4 + offB + (size_t)i * 28 + 24; if (*m > 34) { *m = saSurfaceToVc(*m); fixed++; } }
    return fixed;
}
// Есть ли в блоке (CLST/COL3) хоть какие-то объёмы (сферы/боксы/грани)? Пустой блок = только bbox.
static inline bool colBlockHasGeometry(const uint8_t* blk, size_t n) {
    if (n < 120) return false;
    uint32_t nS = blk[72] | (blk[73] << 8), nB = blk[74] | (blk[75] << 8), nF = blk[76] | (blk[77] << 8);
    return (nS | nB | nF) != 0;
}

// Direct CLSF (float32 COL1-body) -> VC COLL v1 without int16/128 (+/-256m) clamping.
static inline bool clsfToColl(const uint8_t* blk, size_t n, std::vector<uint8_t>& out) {
    if (n < 72 || memcmp(blk + 28, "CED2", 4) == 0) return false;
    const uint8_t* body = blk + 72; size_t bn = n - 72, off = 0;
    auto need = [&](size_t k) { return off + k <= bn; };
    if (!need(4)) return false; uint32_t nS = rd32(body + off); off += 4;
    const uint8_t* sph = body + off; if (nS > 32767 || !need((size_t)nS * 20)) return false; off += (size_t)nS * 20;
    if (!need(4)) return false; uint32_t nL = rd32(body + off); off += 4;
    const uint8_t* lin = body + off; if (nL > 32767 || !need((size_t)nL * 24)) return false; off += (size_t)nL * 24;
    if (!need(4)) return false; uint32_t nB = rd32(body + off); off += 4;
    const uint8_t* box = body + off; if (nB > 32767 || !need((size_t)nB * 28)) return false; off += (size_t)nB * 28;
    if (!need(4)) return false; uint32_t nV = rd32(body + off); off += 4;
    const uint8_t* vtx = body + off; if (nV > 32767 || !need((size_t)nV * 12)) return false; off += (size_t)nV * 12;
    if (!need(4)) return false; uint32_t nF = rd32(body + off); off += 4;
    const uint8_t* fac = body + off; if (nF > 32767 || !need((size_t)nF * 16)) return false;

    float bmin[3] = { 1e30f, 1e30f, 1e30f }, bmax[3] = { -1e30f, -1e30f, -1e30f };
    auto grow = [&](float x, float y, float z) {
        if (x < bmin[0]) bmin[0] = x; if (x > bmax[0]) bmax[0] = x;
        if (y < bmin[1]) bmin[1] = y; if (y > bmax[1]) bmax[1] = y;
        if (z < bmin[2]) bmin[2] = z; if (z > bmax[2]) bmax[2] = z;
    };
    float fmin[3], fmax[3], fctr[3], frad;
    // Detect either COL2/COL3 bounds (min@32, max@44) or COL1/CLST bounds (min@48, max@60).
    auto okBox = [](const float mn[3], const float mx[3]) {
        return std::isfinite(mn[0]) && std::isfinite(mn[1]) && std::isfinite(mn[2]) &&
               std::isfinite(mx[0]) && std::isfinite(mx[1]) && std::isfinite(mx[2]) &&
               mn[0] <= mx[0] && mn[1] <= mx[1] && mn[2] <= mx[2] &&
               std::fabs(mn[0]) < 1e5f && std::fabs(mx[0]) < 1e5f &&
               std::fabs(mn[1]) < 1e5f && std::fabs(mx[1]) < 1e5f &&
               std::fabs(mn[2]) < 1e5f && std::fabs(mx[2]) < 1e5f;
    };
    memcpy(fmin, blk + 48, 12); memcpy(fmax, blk + 60, 12);
    if (okBox(fmin, fmax)) {
        grow(fmin[0], fmin[1], fmin[2]); grow(fmax[0], fmax[1], fmax[2]);
    } else {
        memcpy(fmin, blk + 32, 12); memcpy(fmax, blk + 44, 12);
        memcpy(fctr, blk + 56, 12); memcpy(&frad, blk + 68, 4);
        if (okBox(fmin, fmax)) {
            grow(fmin[0], fmin[1], fmin[2]); grow(fmax[0], fmax[1], fmax[2]);
        }
    }
    for (uint32_t i = 0; i < nS; i++) {
        float sr, sc[3]; memcpy(&sr, sph + (size_t)i * 20, 4); memcpy(sc, sph + (size_t)i * 20 + 4, 12);
        if (!std::isfinite(sr) || sr < 0.f || sr > 1e5f) return false;
        for (int k = 0; k < 3; k++) if (!std::isfinite(sc[k]) || std::fabs(sc[k]) > 1e5f) return false;
        grow(sc[0] - sr, sc[1] - sr, sc[2] - sr); grow(sc[0] + sr, sc[1] + sr, sc[2] + sr);
    }
    for (uint32_t i = 0; i < nB; i++) {
        float mn[3], mx[3]; memcpy(mn, box + (size_t)i * 28, 12); memcpy(mx, box + (size_t)i * 28 + 12, 12);
        for (int k = 0; k < 3; k++) if (!std::isfinite(mn[k]) || !std::isfinite(mx[k]) || mn[k] > mx[k] || std::fabs(mn[k]) > 1e5f || std::fabs(mx[k]) > 1e5f) return false;
        grow(mn[0], mn[1], mn[2]); grow(mx[0], mx[1], mx[2]);
    }
    for (uint32_t i = 0; i < nV; i++) {
        float v[3]; memcpy(v, vtx + (size_t)i * 12, 12);
        for (int k = 0; k < 3; k++) if (!std::isfinite(v[k]) || std::fabs(v[k]) > 1e5f) return false;
        grow(v[0], v[1], v[2]);
    }
    for (uint32_t i = 0; i < nF; i++) {
        const uint8_t* f = fac + (size_t)i * 16;
        if (rd32(f) >= nV || rd32(f + 4) >= nV || rd32(f + 8) >= nV) return false;
    }
    if (bmin[0] > bmax[0]) { bmin[0] = bmin[1] = bmin[2] = -0.5f; bmax[0] = bmax[1] = bmax[2] = 0.5f; }
    float ctr[3] = { (bmin[0] + bmax[0]) * 0.5f, (bmin[1] + bmax[1]) * 0.5f, (bmin[2] + bmax[2]) * 0.5f };
    float dx = (bmax[0] - bmin[0]) * 0.5f, dy = (bmax[1] - bmin[1]) * 0.5f, dz = (bmax[2] - bmin[2]) * 0.5f;
    float rad = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (rad < 0.001f) rad = 0.5f;

    out.assign(blk, blk + 32);
    memcpy(&out[0], "COLL", 4);
    out[29] = 0; // ensure 22-byte name field is NUL-terminated before uint16 modelId
    out.resize(72, 0);
    memcpy(&out[32], &rad, 4);
    memcpy(&out[36], ctr, 12);
    memcpy(&out[48], bmin, 12);
    memcpy(&out[60], bmax, 12);
    auto putU32 = [&](uint32_t v) { uint8_t b4[4]; wr32(b4, v); out.insert(out.end(), b4, b4 + 4); };
    putU32(nS);
    for (uint32_t i = 0; i < nS; i++) {
        const uint8_t* s = sph + (size_t)i * 20;
        out.insert(out.end(), s, s + 16);
        out.push_back(saSurfaceToVc(s[16])); out.push_back(s[17]); out.push_back(0); out.push_back(0);
    }
    putU32(nL);
    if (nL) out.insert(out.end(), lin, lin + (size_t)nL * 24);
    putU32(nB);
    for (uint32_t i = 0; i < nB; i++) {
        const uint8_t* b = box + (size_t)i * 28;
        out.insert(out.end(), b, b + 24);
        out.push_back(saSurfaceToVc(b[24])); out.push_back(b[25]); out.push_back(0); out.push_back(0);
    }
    putU32(nV);
    if (nV) out.insert(out.end(), vtx, vtx + (size_t)nV * 12);
    putU32(nF);
    for (uint32_t i = 0; i < nF; i++) {
        const uint8_t* f = fac + (size_t)i * 16;
        out.insert(out.end(), f, f + 12);
        out.push_back(saSurfaceToVc(f[12])); out.push_back(0); out.push_back(0); out.push_back(0);
    }
    clsPad4(out);
    return true;
}

// Один блок .cls -> COLL/COL3 блок. Пустой вектор при ошибке.
static inline bool clsBlockToCol(const uint8_t* blk, size_t n, std::vector<uint8_t>& out, ClsStats& st) {
    uint32_t f = clsFourcc(blk);
    if (n >= 32 && memcmp(blk + 28, "CED2", 4) == 0) return false;
    if (f == FCC_CLST) {
        if (n < 72) { st.bad++; return false; }
        out.assign(blk, blk + n); memcpy(&out[0], "COL3", 4); clsSwapBounds(&out[32]); clsPad4(out); st.matFixed += fixColBlockMaterials(out.data(), out.size()); st.clst++; return true;
    }
    if (f == FCC_CLSF || f == FCC_BOLL || f == FCC_COLL) {
        if (!clsfToColl(blk, n, out)) { st.bad++; return false; }
        if (f == FCC_CLSF) st.clsf++; else st.passthru++;
        return true;
    }
    out.assign(blk, blk + n); clsPad4(out); st.matFixed += fixColBlockMaterials(out.data(), out.size()); st.passthru++; return true;
}

// Перебор блоков (терпимо к мусору между блоками и к обрезанному хвосту)
template <class Fn> static inline void clsForEachBlock(const uint8_t* d, size_t n, Fn fn) {
    size_t idx = 0;
    while (idx + 8 <= n) {
        size_t pos = std::string::npos;
        for (size_t i = idx; i + 8 <= n; i++) if (isClsBlockFourcc(rd32(d + i))) { pos = i; break; }
        if (pos == std::string::npos) break;
        uint32_t len = rd32(d + pos + 4); size_t end = pos + 8 + (size_t)len; if (end > n || len < 24) end = n;
        fn(d + pos, end - pos);
        idx = end;
    }
}

static inline std::vector<uint8_t> convertClsToCol(const std::vector<uint8_t>& cls, ClsStats& st) {
    std::vector<uint8_t> out, blk;
    clsForEachBlock(cls.data(), cls.size(), [&](const uint8_t* b, size_t n) { st.blocks++; if (clsBlockToCol(b, n, blk, st)) out.insert(out.end(), blk.begin(), blk.end()); });
    return out;
}
static inline std::vector<uint8_t> convertClsToCol(const std::vector<uint8_t>& cls, int& blocks) { ClsStats st; auto r = convertClsToCol(cls, st); blocks = st.blocks; return r; }

// Имена моделей в .cls (для индекса VFS)
static inline void clsModelNames(const uint8_t* d, size_t n, std::vector<std::string>& names) {
    clsForEachBlock(d, n, [&](const uint8_t* b, size_t bn) { if (bn >= 32) names.emplace_back((const char*)b + 8, strnlen((const char*)b + 8, 22)); });
}

// In-place вариант для IMG-хука (размер блока не меняется: CLST -> COL3 + перестановка bounds; CLSF пропускаем)
static inline int fixClsInplace(uint8_t* buf, uint32_t n) {
    uint32_t pos = 0; int fixed = 0;
    while (pos + 8 <= n) {
        uint32_t fourcc = rd32(buf + pos);
        if (fourcc == FCC_CLST) { memcpy(buf + pos, "COL3", 4); if (pos + 72 <= n) clsSwapBounds(buf + pos + 32); fixed++; }
        if (rd32(buf + pos) == FCC_COL3) { uint32_t l = rd32(buf + pos + 4); if (l && pos + 8 + (size_t)l <= n) fixColBlockMaterials(buf + pos, 8 + l); }
        else if (fourcc != FCC_COL3 && fourcc != FCC_COLL && fourcc != FCC_COL2 && fourcc != FCC_CLSF) break;
        uint32_t len = rd32(buf + pos + 4); if (!len) break;
        pos += 8 + len;
    }
    return fixed;
}

// ---------------------------------------------------------------------------
// Габариты модели из RW-геометрии (для коллизии-заглушки: bbox без объёмов)
//   Обходим CLUMP -> GEOMLIST -> GEOMETRY -> STRUCT; берём вершины первого morph target'а
//   (или bounding sphere, если вершин нет). Трансформации фреймов не учитываем (у карт они единичные).
// ---------------------------------------------------------------------------
struct GeomBounds { float mn[3] = { 1e9f, 1e9f, 1e9f }, mx[3] = { -1e9f, -1e9f, -1e9f }; int geoms = 0; bool valid() const { return geoms > 0 && mn[0] <= mx[0]; } };
static inline void geomBoundsAddPoint(GeomBounds& gb, const float* v) { for (int k = 0; k < 3; k++) { if (v[k] < gb.mn[k]) gb.mn[k] = v[k]; if (v[k] > gb.mx[k]) gb.mx[k] = v[k]; } }
static inline void geomBoundsFromStruct(const uint8_t* d, size_t n, GeomBounds& gb) {
    if (n < 16) return;
    uint32_t flags = rd32(d), numTris = rd32(d + 4), numVerts = rd32(d + 8), numMorph = rd32(d + 12);
    bool withF = geometryStructSize(d, n, true) == n; bool noF = geometryStructSize(d, n, false) == n;
    if (!withF && !noF) return;
    size_t off = 16 + (withF ? 12 : 0);
    if (!(flags & 0x01000000)) {
        uint32_t numTex = (flags >> 16) & 0xFF; if (numTex == 0) numTex = (flags & 0x04 ? 1 : 0) + (flags & 0x80 ? 2 : 0);
        if (flags & 0x08) off += (size_t)numVerts * 4;
        off += (size_t)numTex * numVerts * 8 + (size_t)numTris * 8;
    }
    if (!numMorph || off + 24 > n) return;
    float sph[4]; memcpy(sph, d + off, 16); uint32_t hasV = rd32(d + off + 16); off += 24;
    bool any = false;
    if (hasV && !(flags & 0x01000000) && off + (size_t)numVerts * 12 <= n) {
        for (uint32_t i = 0; i < numVerts; i++) { float v[3]; memcpy(v, d + off + i * 12, 12); if (v[0] == v[0] && v[1] == v[1] && v[2] == v[2] && fabsf(v[0]) < 1e5f && fabsf(v[1]) < 1e5f && fabsf(v[2]) < 1e5f) { geomBoundsAddPoint(gb, v); any = true; } }
    }
    if (!any && sph[3] > 0 && sph[3] < 1e5f) { float a[3] = { sph[0] - sph[3], sph[1] - sph[3], sph[2] - sph[3] }, b[3] = { sph[0] + sph[3], sph[1] + sph[3], sph[2] + sph[3] }; geomBoundsAddPoint(gb, a); geomBoundsAddPoint(gb, b); any = true; }
    if (any) gb.geoms++;
}
static inline void collectGeometryBounds(const uint8_t* p, size_t n, GeomBounds& gb, int depth = 0) {
    size_t off = 0;
    while (off + 12 <= n) {
        uint32_t id = rd32(p + off), sz = rd32(p + off + 4);
        if (sz > n - off - 12) sz = (uint32_t)(n - off - 12);
        const uint8_t* body = p + off + 12;
        if (id == rwGEOMETRY && sz >= 12 + 16 && rd32(body) == rwSTRUCT) { uint32_t ssz = rd32(body + 4); if (ssz > sz - 12) ssz = sz - 12; geomBoundsFromStruct(body + 12, ssz, gb); }
        else if (depth < 16 && (id == rwCLUMP || id == rwGEOMLIST)) collectGeometryBounds(body, sz, gb, depth + 1);
        off += 12 + sz;
    }
}

// ---------------------------------------------------------------------------
// Строгая проверка готового (нормализованного) DFF: сможет ли его прочитать RpClumpStreamRead SA.
// Возвращает пустую строку, если модель в норме, иначе — причину. Такие .mod плагин не публикует вовсе:
// игра бы приняла файл, RW отверг бы его при чтении, и модель осталась бы без RwClump (у педа/игрока это
// падение 0x749B7B, у объекта карты — невидимый объект и мусор в стриминге).
// ---------------------------------------------------------------------------
static const uint32_t rwSKIN_PLG = 0x116, rwHANIM_PLG = 0x11E;
static const uint32_t rwBINMESH_PLG = 0x50E, rwATOMIC_ID = 0x14;
struct DffCheck { int atomics = 0, geoms = 0, frames = 0, badGeom = 0, skin = 0, emptyGeom = 0, hugeGeom = 0; int badMat = 0, badBin = 0, badSkin = 0, badAtomic = 0; char why[160] = {0}; };
// v6.6.1: глубокая проверка геометрии: индексы материалов треугольников < numMaterials, индексы BinMesh < numVerts и
// materialIndex сплитов < numMaterials, у скина numBones <= 64 и все индексы костей < numBones, атомик ссылается на
// существующие frame/geometry. Такие ошибки RW читает без жалоб, а D3D9-пайплайн SA (0x754AE0..0x7580B3, сборка индексного
// буфера / vertex declaration) падает на них: EIP 0x754B1C, ESI = адрес за концом буфера индексов.
static inline bool geometryDeepCheck(const RwNode& geo, DffCheck& c) {
    const uint8_t* d = nullptr; size_t n = 0;
    for (auto& g : geo.kids) if (g.id == rwSTRUCT && !g.container) { d = g.data.data(); n = g.data.size(); break; }
    if (!d || n < 16) return true;
    uint32_t flags = rd32(d), numTris = rd32(d + 4), numVerts = rd32(d + 8);
    uint32_t numMat = 0;
    for (auto& g : geo.kids) if (g.id == rwMATLIST && g.container && !g.kids.empty() && g.kids[0].id == rwSTRUCT && g.kids[0].data.size() >= 4) numMat = rd32(g.kids[0].data.data());
    if (!(flags & 0x01000000) && numMat) {
        size_t off = 16; uint32_t numTex = (flags >> 16) & 0xFF; if (numTex == 0) numTex = (flags & 0x04 ? 1 : 0) + (flags & 0x80 ? 2 : 0);
        if (flags & 0x08) off += (size_t)numVerts * 4; off += (size_t)numTex * numVerts * 8;
        if (off + (size_t)numTris * 8 <= n) for (uint32_t t = 0; t < numTris; t++) {
            const uint8_t* tr = d + off + (size_t)t * 8; uint16_t v2 = rd16(tr), v1 = rd16(tr + 2), mat = rd16(tr + 4), v3 = rd16(tr + 6);
            if (mat >= numMat || v1 >= numVerts || v2 >= numVerts || v3 >= numVerts) { c.badMat++; if (!c.why[0]) snprintf(c.why, sizeof c.why, "triangle %u: material %u/%u verts %u,%u,%u/%u", t, mat, numMat, v1, v2, v3, numVerts); return false; }
        }
    }
    for (auto& g : geo.kids) if (g.id == rwEXTENSION && g.container) for (auto& e : g.kids) {
        if (e.id == rwBINMESH_PLG && !e.container && e.data.size() >= 12) {
            const uint8_t* b = e.data.data(); size_t bn = e.data.size(); uint32_t nSplit = rd32(b + 4), total = rd32(b + 8); size_t o = 12; uint32_t sum = 0;
            for (uint32_t sI = 0; sI < nSplit; sI++) {
                if (o + 8 > bn) { c.badBin++; if (!c.why[0]) snprintf(c.why, sizeof c.why, "binmesh truncated at split %u", sI); return false; }
                uint32_t cnt = rd32(b + o), mi = rd32(b + o + 4); o += 8;
                if (numMat && mi >= numMat) { c.badBin++; if (!c.why[0]) snprintf(c.why, sizeof c.why, "binmesh split %u: material %u/%u", sI, mi, numMat); return false; }
                if (o + (size_t)cnt * 4 > bn) { c.badBin++; if (!c.why[0]) snprintf(c.why, sizeof c.why, "binmesh split %u: %u indices exceed chunk", sI, cnt); return false; }
                for (uint32_t k = 0; k < cnt; k++) { uint32_t ix = rd32(b + o + (size_t)k * 4); if (ix >= numVerts) { c.badBin++; if (!c.why[0]) snprintf(c.why, sizeof c.why, "binmesh split %u index %u/%u", sI, ix, numVerts); return false; } }
                o += (size_t)cnt * 4; sum += cnt;
            }
            (void)total;
        } else if (e.id == rwSKIN_PLG && !e.container && e.data.size() >= 4) {
            const uint8_t* sk = e.data.data(); size_t sn = e.data.size(); uint32_t numBones = sk[0], numUsed = sk[1];
            if (numBones == 0 || numBones > 64 || numUsed > numBones) { c.badSkin++; if (!c.why[0]) snprintf(c.why, sizeof c.why, "skin: %u bones, %u used", numBones, numUsed); return false; }
            size_t o = 4 + numUsed; if (o + (size_t)numVerts * 20 > sn) { c.badSkin++; if (!c.why[0]) snprintf(c.why, sizeof c.why, "skin data truncated"); return false; }
            for (uint32_t v = 0; v < numVerts; v++) for (int k = 0; k < 4; k++) if (sk[o + (size_t)v * 4 + k] >= numBones) { c.badSkin++; if (!c.why[0]) snprintf(c.why, sizeof c.why, "skin: vertex %u bone %u/%u", v, sk[o + (size_t)v * 4 + k], numBones); return false; }
        }
    }
    return true;
}
static inline void dffCheckWalk(const std::vector<RwNode>& kids, DffCheck& c, int depth) {
    for (auto& k : kids) {
        if (k.id == rwATOMIC && k.container) c.atomics++;
        if (k.id == rwFRAMELIST && k.container && !k.kids.empty() && k.kids[0].id == rwSTRUCT && k.kids[0].data.size() >= 4) c.frames += (int)rd32(k.kids[0].data.data());
        if (k.id == rwGEOMETRY && k.container) {
            c.geoms++;
            bool ok = false;
            for (auto& g : k.kids) {
                if (g.id == rwSTRUCT && !g.container) {
                    const uint8_t* d = g.data.data(); size_t n = g.data.size();
                    if (n >= 16) {
                        uint32_t numTris = rd32(d + 4), numVerts = rd32(d + 8), numMorph = rd32(d + 12);
                        if (numVerts == 0 || numTris == 0) c.emptyGeom++;          // пустая геометрия RW читает нормально — не ошибка
                        if (numVerts > 200000 || numTris > 400000 || numMorph == 0 || numMorph > 8) c.hugeGeom++;
                        else ok = geometryStructSize(d, n, false) == n || geometryStructSize(d, n, true) == n;
                    }
                    break;
                }
            }
            for (auto& g : k.kids) if (g.id == rwEXTENSION && g.container) for (auto& e : g.kids) if (e.id == rwSKIN_PLG) { c.skin++; break; }
            if (ok) ok = geometryDeepCheck(k, c);
            if (!ok) c.badGeom++;
            continue;
        }
        if (k.container && depth < 32) dffCheckWalk(k.kids, c, depth + 1);
    }
}
static inline std::string validateDff(const std::vector<uint8_t>& dff, bool allowSkin = true) {
    if (dff.size() < 12 + 12) return "too small";
    if (rd32(&dff[0]) != rwCLUMP) return rd32(&dff[0]) == rwUVANIMDICT ? "" : "root is not a CLUMP";
    uint32_t sz = rd32(&dff[4]); if ((uint64_t)sz + 12 > dff.size()) return "root chunk size exceeds file";
    std::vector<RwNode> roots;
    if (!parseChildren(dff.data(), dff.size(), roots, 0) || roots.empty() || !roots[0].container) return "RW tree does not parse";
    DffCheck c; dffCheckWalk(roots[0].kids, c, 0);
    char t[160];
    if (c.atomics == 0) return "no atomics (nothing to render)";
    if (c.geoms == 0) return "no geometry";
    if (c.frames == 0) return "no frames";
    if (c.badGeom) { if (c.badMat || c.badBin || c.badSkin) { snprintf(t, sizeof t, "geometry indices out of range (%s) - would crash the D3D9 pipeline (EIP 0x754B1C)", c.why); return t; }
                     snprintf(t, sizeof t, "%d of %d geometry struct(s) malformed (%d empty, %d oversized)", c.badGeom, c.geoms, c.emptyGeom, c.hugeGeom); return t; }
    if (c.skin && !allowSkin) return "skinned model (ped skin) - not a map object";
    return "";
}

// Блок COL3 "только bbox" (120 байт): имя модели, границы, без объёмов (flags=0 -> SA выключает коллизию у объекта, но габариты для рендера/секторов есть)
static inline void appendBoundsColBlock(std::vector<uint8_t>& out, const std::string& name, const float mn[3], const float mx[3]) {
    size_t h = out.size(); out.resize(h + 120, 0); uint8_t* b = &out[h];
    memcpy(b, "COL3", 4); wr32(b + 4, 112);
    memcpy(b + 8, name.c_str(), name.size() < 22 ? name.size() : 22);
    float c[3], r = 0; for (int k = 0; k < 3; k++) c[k] = (mn[k] + mx[k]) * 0.5f;
    for (int k = 0; k < 3; k++) r += (mx[k] - c[k]) * (mx[k] - c[k]); r = sqrtf(r);
    memcpy(b + 32, mn, 12); memcpy(b + 44, mx, 12); memcpy(b + 56, c, 12); memcpy(b + 68, &r, 4);
}

// ---------------------------------------------------------------------------
// Legacy .ani shim conversion. Normal mobile ANP3 already has the layout
// [magic][name 24][count][groupVal][clips starting at +36]. An older shim
// inserted one extra word at +36, so its clips start at +40. Only convert
// after SniffAnimNames has rejected the original and validate the result.
// ---------------------------------------------------------------------------
static inline bool isBrAni(const uint8_t* d, size_t n) {
    // A printable word at +4 is only a candidate for the legacy layout;
    // mobile ANP3 names also start at +4. The caller checks the real header
    // first, and only converts if it is invalid.
    if (n < 0x28 || memcmp(d, "ANP3", 4) != 0) return false;
    for (int i = 4; i < 8; i++) if (d[i] < 0x20 || d[i] >= 0x7F) return false;
    return rd32(d + 0x20) < 64u * 1024 * 1024; // ignored groupVal or old shim size
}

static inline bool fixAniInplace(uint8_t* buf, uint32_t n) {
    if (!isBrAni(buf, n) || n <= 40) return false;
    memmove(buf + 36, buf + 40, n - 40); // remove the shim word before clip data
    memset(buf + n - 4, 0, 4);
    return true;
}

static inline bool convertAniToIfp(std::vector<uint8_t>& d) {
    if (!fixAniInplace(d.data(), (uint32_t)d.size())) return false;
    d.resize(d.size() - 4);
    return true;
}

// Верхняя граница размера данных в буфере стриминга, вычисленная из самого содержимого
//   (не зависит от CStreaming::ms_aInfoForModel — таблица переезжает при fastman92 Limit Adjuster)
static inline uint32_t guessBufferSize(const uint8_t* p) {
    if (rd32(p) == MOD_MAGIC) return MOD_HDR + rd32(p + 8) * MOD_BLOCK;
    return 0;
}


// v6.4.1: минимальный валидный DFF (RW 3.6.0.3): 1 фрейм, 1 геометрия (1 вырожденный треугольник в нуле), 1 материал без
// текстуры, 1 атомик. Подставляется вместо модели, которую RenderWare SA раз за разом отвергает (стриминг иначе зацикливается).
inline std::vector<uint8_t> buildDummyDff() {
    struct W {
        std::vector<uint8_t> b; std::vector<size_t> st;
        void u8(uint8_t v) { b.push_back(v); }
        void u16(uint16_t v) { for (int i = 0; i < 2; i++) b.push_back((uint8_t)(v >> (8 * i))); }
        void u32(uint32_t v) { for (int i = 0; i < 4; i++) b.push_back((uint8_t)(v >> (8 * i))); }
        void f32(float v) { uint32_t u; memcpy(&u, &v, 4); u32(u); }
        void open(uint32_t type) { u32(type); u32(0); u32(0x1803FFFF); st.push_back(b.size()); }
        void close() { size_t s = st.back(); st.pop_back(); uint32_t len = (uint32_t)(b.size() - s); memcpy(&b[s - 8], &len, 4); }
    } w;
    w.open(0x10);                                   // Clump
      w.open(0x01); w.u32(1); w.u32(0); w.u32(0); w.close();
      w.open(0x0E);                                 // Frame List
        w.open(0x01); w.u32(1);
          w.f32(1); w.f32(0); w.f32(0);  w.f32(0); w.f32(1); w.f32(0);  w.f32(0); w.f32(0); w.f32(1);
          w.f32(0); w.f32(0); w.f32(0);  w.u32(0xFFFFFFFF); w.u32(0);
        w.close();
        w.open(0x03); w.close();                    // frame extension (пустое)
      w.close();
      w.open(0x1A);                                 // Geometry List
        w.open(0x01); w.u32(1); w.close();
        w.open(0x0F);                               // Geometry
          w.open(0x01);
            w.u32(0x00000002);                      // flags: rpGEOMETRYPOSITIONS, 0 UV, native 0
            w.u32(1); w.u32(3); w.u32(1);           // triangles, vertices, morph targets
            w.u16(1); w.u16(0); w.u16(0); w.u16(2); // triangle: v2 v1 matId v3
            w.f32(0); w.f32(0); w.f32(0); w.f32(0.05f); w.u32(1); w.u32(0);   // sphere, hasVertices, hasNormals
            for (int i = 0; i < 3; i++) { w.f32(0); w.f32(0); w.f32(0); }
          w.close();
          w.open(0x08);                             // Material List
            w.open(0x01); w.u32(1); w.u32(0xFFFFFFFF); w.close();
            w.open(0x07);                           // Material
              w.open(0x01); w.u32(0); w.u8(255); w.u8(255); w.u8(255); w.u8(255); w.u32(0); w.u32(0); w.f32(1); w.f32(1); w.f32(1); w.close();
              w.open(0x03); w.close();
            w.close();
          w.close();
          w.open(0x03); w.close();
        w.close();
      w.close();
      w.open(0x14);                                 // Atomic
        w.open(0x01); w.u32(0); w.u32(0); w.u32(5); w.u32(0); w.close();
        w.open(0x03); w.close();
      w.close();
      w.open(0x03); w.close();
    w.close();
    return w.b;
}
// ---------------------------------------------------------------------------
// ANP2/ANP3 animation packages (San Andreas / Black Russia)
//
// The PC packages start [magic][size][blockName 24][numAnims]...; the SA
// mobile ones (what the Black Russia common.zip carries) have no root size
// and one extra framesAllocSize per block: [magic][blockName 24][numAnims]
// [framesAllocSize].... This walks either variant and collects the animation
// names, so the game can tell whether a custom package really carries the
// animation set it needs - without building any game objects first.
// ---------------------------------------------------------------------------

inline uint32 SniffU32(const uint8 *p) { return (uint32)p[0] | ((uint32)p[1] << 8) | ((uint32)p[2] << 16) | ((uint32)p[3] << 24); }

// Advance past a VC IFP chunk (all chunk payloads are four-byte aligned).
// The game reads NAME/ANIM/INFO payloads into a 256-byte stack buffer, so
// validate lengths before giving an untrusted custom file to that reader.
inline bool
SniffVCChunk(const uint8 *data, size_t end, size_t &pos, const char *ident,
             size_t &start, uint32 &length)
{
    if(pos > end || end - pos < 8 || memcmp(data + pos, ident, 4) != 0)
        return false;
    length = SniffU32(data + pos + 4);
    if(length > end - pos - 8)
        return false;
    start = pos + 8;
    size_t aligned = ((size_t)length + 3) & ~(size_t)3;
    if(aligned > end - start)
        return false;
    pos = start + aligned;
    return true;
}

inline bool
SniffVCAnimNames(const uint8 *data, size_t size, char (*outNames)[24],
                 int maxNames, int &numNames, char *blockName)
{
    numNames = 0;
    if(data == nil || size < 24 || memcmp(data, "ANPK", 4) != 0)
        return false;
    uint32 rootLength = SniffU32(data + 4);
    if(rootLength < 16 || rootLength > size - 8)
        return false;
    size_t end = 8 + rootLength, pos = 8, start;
    uint32 length;
    if(!SniffVCChunk(data, end, pos, "INFO", start, length) ||
       length < 6 || length > 256)
        return false;
    uint32 numAnims = SniffU32(data + start);
    if(numAnims == 0 || numAnims > 2500 || numAnims > (uint32)maxNames ||
       memchr(data + start + 4, '\0', length - 4) == nil ||
       strlen((const char*)(data + start + 4)) >= 20)
        return false;
    if(blockName){
        memcpy(blockName, data + start + 4, strlen((const char*)(data + start + 4)) + 1);
    }

    for(uint32 a = 0; a < numAnims; a++){
        if(!SniffVCChunk(data, end, pos, "NAME", start, length) ||
           length == 0 || length > 24 || memchr(data + start, '\0', length) == nil)
            return false;
        if(numNames < maxNames){
            if(outNames){
                memcpy(outNames[numNames], data + start, length);
                outNames[numNames][23] = '\0';
            }
            numNames++;
        }
        // DGAN and CPAN are containers; the game reads their headers and
        // immediately reads the INFO/ANIM child, without skipping the body.
        if(pos > end || end - pos < 8 || memcmp(data + pos, "DGAN", 4) != 0)
            return false;
        pos += 8;
        if(!SniffVCChunk(data, end, pos, "INFO", start, length) || length < 4 || length > 256)
            return false;
        uint32 numSeq = SniffU32(data + start);
        if(numSeq > 4096)
            return false;
        for(uint32 sq = 0; sq < numSeq; sq++){
            if(pos > end || end - pos < 8 || memcmp(data + pos, "CPAN", 4) != 0)
                return false;
            pos += 8;
            if(!SniffVCChunk(data, end, pos, "ANIM", start, length) ||
               length < 32 || length > 256 ||
               memchr(data + start, '\0', length < 24 ? length : 24) == nil)
                return false;
            uint32 numFrames = SniffU32(data + start + 28);
            if(numFrames == 0)
                continue;
            if(numFrames > 65535 || pos > end || end - pos < 8)
                return false;
            uint32 frameSize;
            if(memcmp(data + pos, "KRTS", 4) == 0) frameSize = 0x2C;
            else if(memcmp(data + pos, "KRT0", 4) == 0) frameSize = 0x20;
            else if(memcmp(data + pos, "KR00", 4) == 0) frameSize = 0x14;
            else return false;
            size_t frameStart = pos + 8;
            if((uint64)numFrames * frameSize > end - frameStart ||
               SniffU32(data + pos + 4) != numFrames * frameSize)
                return false;
            pos = frameStart + numFrames * frameSize;
        }
    }
    return numNames > 0;
}

// The game looks up animation blocks by filename. The block inside a custom
// ANPK must be the same one, and ped must at least contain its base movement
// clips; otherwise keep the VC dictionary instead of committing a broken one.
inline bool
VCAnimNameEqual(const char *a, const char *b)
{
    if(a == nil || b == nil) return false;
    while(*a && *b){
        unsigned char ca = (unsigned char)*a++, cb = (unsigned char)*b++;
        if(ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
        if(cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
        if(ca != cb) return false;
    }
    return *a == *b;
}

inline bool
VCAnimHasPedCore(const char (*names)[24], int count)
{
    if(names == nil || count <= 0) return false;
    bool walk = false, idle = false;
    for(int i = 0; i < count; i++){
        if(VCAnimNameEqual(names[i], "walk_civi")) walk = true;
        if(VCAnimNameEqual(names[i], "idle_stance")) idle = true;
    }
    return walk && idle;
}

// Collect animation names from either VC's ANPK chunk tree or a compact
// ANP2/ANP3 dictionary. blockName, if supplied, is the name stored in an
// ANPK file; it is used to reject a replacement for the wrong streaming slot.
// outNames may be nil when validating a compact dictionary without collecting
// its names (the ANPK validator still requires a destination buffer).
inline bool
SniffAnimNames(const uint8 *data, size_t size, char (*outNames)[24], int maxNames,
               int &numNames, char *blockName = nil)
{
    numNames = 0;
    if(blockName) blockName[0] = '\0';
    if(data == nil || size < 8)
        return false;
    if(memcmp(data, "ANPK", 4) == 0)
        return SniffVCAnimNames(data, size, outNames, maxNames, numNames, blockName);
    if(size < 40)
        return false;
    bool isANP3 = memcmp(data, "ANP3", 4) == 0;
    if(!isANP3 && memcmp(data, "ANP2", 4) != 0)
        return false;

    animfile::ANP23Header header;
    if(!animfile::ParseANP23Header(data + 4, size - 4, size, header) ||
       header.numAnims > (uint32)maxNames)
        return false;

    // Both headers end at +36. Walk exactly the declared number of clips:
    // real .ani exporters leave padding and sometimes old frame data behind
    // the last animation; those bytes are not additional animation blocks.
    size_t pos = 36;
    uint32 nonEmptyClips = 0;
    for(uint32 a = 0; a < header.numAnims; a++){
        if(pos > size || size - pos < (isANP3 ? 36u : 28u))
            return false;
        if(data[pos] <= 0x20 || data[pos] >= 0x7F)
            return false;
        uint32 numSeq = SniffU32(data + pos + 24);
        uint32 framesSz = isANP3 ? SniffU32(data + pos + 28) : 0;
        uint32 animNameOff = pos;
        pos += isANP3 ? 36 : 28;   // ANP3 adds frame data size and an unused word
        if(numSeq > 4096 || numNames >= maxNames)
            return false;
        if(numSeq == 0 && isANP3 && framesSz != 0)
            return false;
        if(numSeq > 0)
            nonEmptyClips++;
        if(outNames){
            memcpy(outNames[numNames], data + animNameOff, 23);
            outNames[numNames][23] = '\0';
        }
        numNames++;
        for(uint32 sq = 0; sq < numSeq; sq++){
            if(pos > size || size - pos < 36)
                return false;
            uint32 frameType = SniffU32(data + pos + 24);
            uint32 numFrames = SniffU32(data + pos + 28);
            pos += 36;
            uint32 fsz;
            switch(frameType){
            case 1: fsz = 0x14; break;
            case 2: fsz = 0x20; break;
            case 3: fsz = 0x0A; break;
            case 4: fsz = 0x10; break;
            default: return false;
            }
            if(numFrames > 65535 || fsz * (uint64)numFrames > size - pos)
                return false;
            pos += fsz * (size_t)numFrames;
        }
    }
    return nonEmptyClips > 0 && numNames == (int)header.numAnims;
}

} // namespace br
