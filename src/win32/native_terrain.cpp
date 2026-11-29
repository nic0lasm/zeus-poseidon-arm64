// Fonctions du terrain réécrites pour l'hôte : étapes 1 à 4 de docs/engine/terrain.md §10.
//
// Ce sont les premières fonctions natives de la simulation : leurs résultats entrent dans l'état
// du jeu (le générateur aléatoire l'écrit directement), si bien que la comparaison de l'état tour
// par tour (docs/equivalence.md) les juge, en plus de la vérification appel par appel.
//
//   1. FUN_004488c0 : le générateur aléatoire (§5). Ses copies en ligne dans d'autres fonctions
//      restent émulées.
//   2. FUN_00496010, FUN_00496080 : dans le losange jouable, près de son bord (§2). Réécrites
//      pour FUN_004a0dc0 natif, mais pas interceptées : l'appel d'une fonction native par
//      l'émulateur coûte environ 140 ns, plus que leur quinzaine d'instructions émulées. Sur
//      poseidon (28 millions d'appels), les intercepter rendait le scénario 12 % plus lent.
//   3. FUN_0049cae0 : nombre des 8 voisines portant un masque (§5).
//   4. FUN_004a0dc0 : rectangle libre pour bâtir (§9), et FUN_00496b50 : rectangle contenant un
//      point réservé de la carte.
//
// Les motifs de voisinage de l'étape 3 (FUN_004a2510, FUN_004a2180, FUN_004a2590, FUN_004a2ac0)
// ne sont appelés par aucun des scénarios : rien ne prouverait leur réécriture, ils restent à
// l'original.
//
// Chaque fonction rend aussi les bits hauts de EAX que l'original y laisse (les tests ne
// posent que AL) : le banc d'équivalence compare EAX entier. Une fonction n'est remplacée que si
// son code a l'empreinte attendue (FNV-1a sur toute la fonction).

#include <cstdint>
#include <cstring>
#include <optional>

#include "win32/game_gog.h"
#include "win32/native.h"
#include "win32/process.h"

namespace zeus::win32 {
namespace {

using namespace gog;

// Lectures et écritures dans la mémoire du jeu ; adresses calculées en 32 bits, comme dans le
// jeu, y compris pour un indice négatif.
uint32_t u32(Cpu& cpu, uint32_t address) {
    uint32_t value;
    std::memcpy(&value, cpu.host(address), 4);
    return value;
}

int32_t i32(Cpu& cpu, uint32_t address) { return static_cast<int32_t>(u32(cpu, address)); }

int16_t s16(Cpu& cpu, uint32_t address) {
    int16_t value;
    std::memcpy(&value, cpu.host(address), 2);
    return value;
}

void put32(Cpu& cpu, uint32_t address, uint32_t value) { std::memcpy(cpu.host(address), &value, 4); }

int32_t arg(Cpu& cpu, int n) { return static_cast<int32_t>(cpu.arg(n)); }

// Résultat d'un test : AL vaut 0 ou 1, les autres octets ceux du dernier calcul de l'original.
uint32_t with_al(uint32_t eax, bool value) { return (eax & 0xFFFFFF00u) | (value ? 1u : 0u); }

uint64_t fingerprint(Cpu& cpu, uint32_t start, uint32_t end) {
    uint64_t hash = 0xCBF29CE484222325ull;
    for (uint32_t a = start; a < end; ++a) hash = (hash ^ *cpu.host(a)) * 0x100000001B3ull;
    return hash;
}

// FUN_004488c0 : range le dernier tirage de 7 bits dans l'anneau de 100, puis fait avancer les
// deux registres à décalage de 31 bits de 31 pas (bit 0 xor bit 4 réinjecté en bit 30) et en
// tire 15, 7 et 3 bits. Rend en EAX les 15 bits du second registre.
uint32_t random_next(Cpu& cpu) {
    int32_t slot = i32(cpu, kRandomRingIndex);
    put32(cpu, kRandomRing + 4 * static_cast<uint32_t>(slot), u32(cpu, kRandom7));
    ++slot;
    put32(cpu, kRandomRingIndex, slot < 100 ? static_cast<uint32_t>(slot) : 0u);
    uint32_t a = u32(cpu, kRandomA), b = u32(cpu, kRandomB);
    for (int step = 0; step < 31; ++step) {
        const uint32_t in_a = ((a >> 4) ^ a) & 1, in_b = ((b >> 4) ^ b) & 1;
        a >>= 1;
        b >>= 1;
        if (in_a) a |= 0x40000000;
        if (in_b) b |= 0x40000000;
    }
    put32(cpu, kRandomA, a);
    put32(cpu, kRandom15, a & 0x7FFF);
    put32(cpu, kRandom7, a & 0x7F);
    put32(cpu, kRandom3, a & 7);
    put32(cpu, kRandomB, b);
    put32(cpu, kRandomB15, b & 0x7FFF);
    put32(cpu, kRandomB7, b & 0x7F);
    put32(cpu, kRandomB3, b & 7);
    return b & 0x7FFF;
}

// Le losange jouable : deux bornes de colonne et de rangée (kDiamondX, kDiamondY) séparent ses
// quatre côtés, chacun un demi-plan sur x + y ou x - y.
struct Diamond {
    int32_t x, y, left, right, top;
};

Diamond diamond(Cpu& cpu) {
    return {i32(cpu, kDiamondX), i32(cpu, kDiamondY), i32(cpu, kDiamondLeft), i32(cpu, kDiamondRight),
            i32(cpu, kDiamondTop)};
}

// FUN_00496010(x, y) : la case est-elle dans le losange ?
uint32_t in_play_area(Cpu& cpu, int32_t x, int32_t y) {
    const Diamond d = diamond(cpu);
    const auto u = [](int32_t v) { return static_cast<uint32_t>(v); };
    if (x <= d.x) {
        if (y <= d.y) return with_al(u(x + y), x + y >= d.left + d.y);
        return with_al(u(x - y), x - y >= d.x - d.top);
    }
    if (y <= d.y) return with_al(u(x - y), x - y <= d.right - d.y);
    return with_al(u(x + y), x + y <= d.right + d.y + 1);
}

// FUN_00496080(x, y, m) : dans le losange, à moins de m cases de son bord.
uint32_t near_play_edge(Cpu& cpu, int32_t x, int32_t y, int32_t m) {
    const uint32_t inside = in_play_area(cpu, x, y);
    if ((inside & 0xFF) == 0) return inside;
    const Diamond d = diamond(cpu);
    const auto u = [](int32_t v) { return static_cast<uint32_t>(v); };
    if (x <= d.x) {
        if (y <= d.y) return with_al(u(d.left + d.y), x - m + y < d.left + d.y);
        return with_al(u(d.x - d.top), x - y - m < d.x - d.top);
    }
    if (y <= d.y) return with_al(u(d.y), x - y + m > d.right - d.y);
    return with_al(u(d.right + d.y + 1), x + y + m > d.right + d.y + 1);
}

// FUN_0049cae0(masque, case) : nombre des 8 voisines dont la nature porte un des bits du masque.
uint32_t count_neighbours(Cpu& cpu) {
    static constexpr int32_t kNeighbours[] = {-228, -227, 1, 229, 228, 227, -1, -229};  // N, NE… NO
    const uint32_t mask = cpu.arg(0);
    const int32_t tile = arg(cpu, 1);
    uint32_t count = 0;
    for (const int32_t offset : kNeighbours)
        if (u32(cpu, kTileFlags + 4 * static_cast<uint32_t>(tile + offset)) & mask) ++count;
    return count;
}

// FUN_00496b50(x1, y1, x2, y2) : un des points réservés de la carte est-il dans le rectangle ?
// Trois listes de 4 points, les x puis les y : 16 bits, 32 bits, 16 bits. L'original parcourt
// les y avec un pointeur et le laisse dans EAX.
uint32_t area_has_marker(Cpu& cpu) {
    const int32_t x1 = arg(cpu, 0), y1 = arg(cpu, 1), x2 = arg(cpu, 2), y2 = arg(cpu, 3);
    const int32_t left = x1 < x2 ? x1 : x2, right = x1 > x2 ? x1 : x2;
    const int32_t top = y1 < y2 ? y1 : y2, bottom = y1 > y2 ? y1 : y2;
    const auto inside = [&](int32_t x, int32_t y) { return x >= left && x <= right && y >= top && y <= bottom; };
    for (uint32_t ys = kMarkersA + 8; ys < kMarkersA + 16; ys += 2)
        if (inside(s16(cpu, ys - 8), s16(cpu, ys))) return with_al(ys, true);
    for (uint32_t ys = kMarkersB + 16; ys < kMarkersB + 32; ys += 4)
        if (inside(i32(cpu, ys - 16), i32(cpu, ys))) return with_al(ys, true);
    for (uint32_t ys = kMarkersC + 8; ys < kMarkersC + 16; ys += 2)
        if (inside(s16(cpu, ys - 8), s16(cpu, ys))) return with_al(ys, true);
    return with_al(kMarkersC + 16, false);
}

// FUN_004a0dc0(x, y, l, h, masque, image, permet_10000, ignore_personnages, strict) : le rectangle
// de l x h cases est-il libre pour bâtir ? Règles et ordre : docs/engine/terrain.md §9.
// L'original garde deux indicateurs dans les octets bas des emplacements de x et de y (« une case
// porte 0x10000 », « une case ne le porte pas ») et la case de départ dans kBuildOrigin : ils sont
// écrits ici de même.
uint32_t area_buildable(Cpu& cpu) {
    const int32_t x = arg(cpu, 0), y = arg(cpu, 1), w = arg(cpu, 2), h = arg(cpu, 3);
    const uint32_t mask = cpu.arg(4) | 0x10010000;
    const uint32_t image = cpu.arg(5);
    const bool allow_10000 = (cpu.arg(6) & 0xFF) != 0, ignore_walkers = (cpu.arg(7) & 0xFF) != 0,
               strict = (cpu.arg(8) & 0xFF) != 0;
    if (x < 3 || y < 3 || x + w - 1 >= i32(cpu, kMapWidth) - 3 || y + h - 1 >= i32(cpu, kMapHeight) - 3) return 0;
    const uint32_t args = cpu.reg(Cpu::Reg::ESP) + 4;
    uint8_t* with_10000 = cpu.host(args);       // octet bas de x
    uint8_t* without_10000 = cpu.host(args + 4);  // octet bas de y
    *with_10000 = 0;
    *without_10000 = 0;
    const int32_t origin = i32(cpu, kMapOffset) + 228 * y + x;
    put32(cpu, kBuildOrigin, static_cast<uint32_t>(origin));
    const uint32_t allowed = strict ? 0x3DFFDEEF : allow_10000 ? 0x3DFED66F : 0x3DFFD66F;
    for (int32_t row = 0; row < h; ++row) {
        const uint32_t offsets = kBuildOffsets + 0x30 * static_cast<uint32_t>(row);
        for (int32_t column = 0; column < w; ++column) {
            const int32_t tile = i32(cpu, offsets + 8 * static_cast<uint32_t>(column)) + origin;
            if (near_play_edge(cpu, tile % 228, tile / 228, 3) & 0xFF) return 0;
            const uint32_t t = static_cast<uint32_t>(tile);
            const uint32_t flags = u32(cpu, kTileFlags + 4 * t) & mask;
            const uint32_t object = u32(cpu, kTileObject + 4 * t);
            if (object != 0 && *cpu.host(object + 0x18) == 0) return 0;
            if (flags & 0x10000) {
                if (*without_10000) return 0;
                *with_10000 = 1;
            } else {
                if (*with_10000) return 0;
                *without_10000 = 1;
            }
            if (flags & allowed) return 0;
            // Personnages de la case : seuls les types 24 et 6 sont permis, sauf ignore_personnages.
            for (int32_t figure = s16(cpu, kTileFigure + 2 * t); figure != 0;) {
                const uint32_t record = kFigures + 0x184 * static_cast<uint32_t>(figure);
                const uint8_t type = *cpu.host(record + 2);
                if (type != 0x18 && type != 6) {
                    if (!ignore_walkers) return 0;
                    break;
                }
                figure = s16(cpu, record);
            }
            if (image != 0 && u32(cpu, kTileImage + 4 * t) != image - 1) return 0;
        }
    }
    return 1;
}

// --- FUN_00448990 ------------------------------------------------------------------------------
//
// FUN_00448990(x1, y1, x2, y2) recalcule kTileHidden (0, 1 ou 2) dans un rectangle de la carte.
// FUN_00498910 l'appelle sur toute la carte après chaque démolition ou déblaiement, et la
// rotation de la vue aussi : 150 ms émulées sur une grande ville, 1,5 ms ici. Seul ce cas est
// réécrit (rectangle qui couvre toute la carte une fois borné, orientation 0, 2, 4 ou 6) ; les
// autres restent à l'original, ainsi que le cas où une case demande les deux tests des bâtiments
// composés (FUN_005349d0, FUN_00534a00), qui appellent des méthodes de leurs parties.
//
// Pour chaque case (x, y) de la zone jouable, de numéro `case` dans kTileHidden et `t` dans les
// autres grilles (228 y + x + [kMapOffset]), dans l'ordre de l'original :
//   A. t est classée (HiddenScan::classify) : « passée » (t >= 0xCB10, ou 0x10000000 sans
//      bâtiment) mène à B ; « fermée » (0x4000, 0x4000040, ou un bâtiment d'un autre type que
//      0x7B, 0x86, 0xC7) laisse la marque à 0 ; « ouverte » mène à la marche
//      (HiddenScan::rises), qui laisse aussi 0 quand elle monte, et sinon mène à B ;
//   B. type du bâtiment de `case` : 0x86, marque 1 si la case suivante dans la direction (sx, sy)
//      est du même bâtiment, sinon 0, puis C ; 0xC7, marque 2 si kRouteMask porte 0x200, sinon 0,
//      et case suivante ; autre type, C (les deux tests rendent faux : ni sanctuaire ni monument) ;
//   C. les trois voisines proches de la table de l'orientation : une « fermée » laisse la marque ;
//      puis les trois éloignées : une « fermée », ou « ouverte » dont la marche monte, met 1 ;
//      sinon la marque vaut 2.
// Puis, le long d'un bord du losange (quatre parcours selon l'orientation), quatre cases par
// pas : deux mises à 0, deux plafonnées à 1. EAX : la dernière borne lue.

// Voisines (dx, dy) de chaque orientation, que l'original range sur sa pile.
constexpr int32_t kHiddenNear[4][6] = {
    {0, 1, 1, 0, 1, 1}, {-1, 0, -1, 1, 0, 1}, {-1, 0, -1, -1, 0, -1}, {0, -1, 1, -1, 1, 0}};
constexpr int32_t kHiddenFar[4][6] = {
    {1, 2, 2, 2, 2, 1}, {-2, 1, -2, 2, -1, 2}, {-2, -1, -2, -2, -1, -2}, {1, -2, 2, -2, 2, -1}};

enum class HiddenClass { Passed, Closed, Open };

struct HiddenScan {
    Cpu& cpu;
    int32_t sx, sy;

    uint32_t flags(int32_t t) const { return u32(cpu, kTileFlags + 4 * static_cast<uint32_t>(t)); }
    int32_t building(int32_t t) const { return s16(cpu, kTileBuilding + 2 * static_cast<uint32_t>(t)); }
    int32_t height(int32_t t) const { return static_cast<int8_t>(*cpu.host(kTileHeight + static_cast<uint32_t>(t))); }
    int32_t type(int32_t building) const { return s16(cpu, kBuildings + 0x118 * static_cast<uint32_t>(building)); }
    int32_t tile(int32_t x, int32_t y) const { return x + 228 * y + i32(cpu, kMapOffset); }

    HiddenClass classify(int32_t t) const {
        if (t >= 0xCB10) return HiddenClass::Passed;
        const uint32_t f = flags(t);
        if ((f & 0x10000000) && building(t) == 0) return HiddenClass::Passed;
        if ((f & 0x4000) || (f & 0x4000040) == 0x4000040) return HiddenClass::Closed;
        const int32_t b = building(t);
        if (b != 0) {
            const int32_t ty = type(b);
            if (ty != 0x7B && ty != 0x86 && ty != 0xC7) return HiddenClass::Closed;
        }
        return HiddenClass::Open;
    }

    // Marche de 16 pas depuis (x, y) dans la direction (sx, sy) : vrai quand une case est plus
    // haute que la hauteur de t plus le nombre de pas, ou, au premier pas, porte 0x200 sans être
    // plus basse alors que t ne le porte pas. Faux à la sortie du losange (décalé de
    // kDiamondLeft, kDiamondLeftY), quand la ligne dépasse 16, ou après 16 pas.
    bool rises(int32_t x, int32_t y, int32_t t) const {
        const int32_t start = height(t);
        const int32_t dx = i32(cpu, kDiamondLeft), dy = i32(cpu, kDiamondLeftY);
        int32_t xx = x + sx, yy = y + sy;
        for (int32_t step = 0; step < 16; ++step, xx += sx, yy += sy) {
            if ((in_play_area(cpu, xx + dx, yy + dy) & 0xFF) == 0) return false;
            const int32_t t2 = tile(xx, yy), h = height(t2), line = start + step;
            if (h > line) return true;
            if (line > 16) return false;
            if (step == 0 && !(flags(t) & 0x200) && (flags(t2) & 0x200) && h >= start) return true;
        }
        return false;
    }
};

std::optional<uint32_t> mark_hidden(Cpu& cpu) {
    const int32_t orientation = i32(cpu, kViewOrientation);
    if (orientation < 0 || orientation > 6 || (orientation & 1)) return std::nullopt;
    // Bornage des arguments comme l'original, qui réécrit x1, x2 et y2 à leur place.
    const int32_t width = i32(cpu, kMapWidth), height = i32(cpu, kMapHeight);
    const auto bound = [](int32_t v, int32_t last) {
        v = v < 0 ? 0 : v;
        return last < v ? last : v;
    };
    const int32_t x1 = bound(arg(cpu, 0), width - 1), y1 = bound(arg(cpu, 1), height - 1);
    const int32_t x2 = bound(arg(cpu, 2), width - 1), y2 = bound(arg(cpu, 3), height - 1);
    if (x1 != 0 || x2 != width - 1 || y1 != 0 || y2 != height - 1) return std::nullopt;
    const uint32_t args = cpu.reg(Cpu::Reg::ESP) + 4;
    put32(cpu, args, static_cast<uint32_t>(x1));
    put32(cpu, args + 8, static_cast<uint32_t>(x2));
    put32(cpu, args + 12, static_cast<uint32_t>(y2));

    // Si une case demande les tests des bâtiments composés, on rend la main à l'original : il
    // refait tout ce qui suit (table, effacement, marques) avec les mêmes valeurs.
    const uint32_t table = kHiddenDirectionTables + 0x40 * static_cast<uint32_t>(orientation / 2);
    put32(cpu, kHiddenDirections, table);
    std::memset(cpu.host(kTileHidden), 0, 0x32C4 * 4);
    const HiddenScan s{cpu, i32(cpu, table + 0x20), i32(cpu, table + 0x24)};
    const int32_t* near = kHiddenNear[orientation / 2];
    const int32_t* far = kHiddenFar[orientation / 2];
    for (int32_t y = 0; y < i32(cpu, kMapHeight); ++y) {
        const int32_t end = i32(cpu, kRowEndColumn + 4 * static_cast<uint32_t>(y));
        int32_t index = i32(cpu, kRowFirstTile + 4 * static_cast<uint32_t>(y));
        for (int32_t x = i32(cpu, kRowFirstColumn + 4 * static_cast<uint32_t>(y)); x < end; ++x, ++index) {
            uint8_t* mark = cpu.host(kTileHidden + static_cast<uint32_t>(index));
            const int32_t t = s.tile(x, y);
            const HiddenClass here = s.classify(t);
            if (here == HiddenClass::Closed || (here == HiddenClass::Open && s.rises(x, y, t))) continue;
            const int32_t b = s.building(index);
            const int32_t type = s.type(b);
            if ((type & 0xFFFF) == 0x86) {
                *mark = s.building(s.tile(x + s.sx, y + s.sy)) == b ? 1 : 0;
            } else if ((type & 0xFFFF) == 0xC7) {
                *mark = (*cpu.host(kRouteMask + 1 + 2 * static_cast<uint32_t>(index)) & 2) ? 2 : 0;
                continue;
            } else if ((type >= 0x54 && type <= 0x62) || type == 0x75 || (type >= 0x64 && type <= 0x72)) {
                return std::nullopt;  // FUN_0053c2c0 trouverait des parties : FUN_005349d0 et FUN_00534a00
            }
            bool closed = false;
            for (int j = 0; j < 3 && !closed; ++j)
                closed = s.classify(s.tile(x + near[2 * j], y + near[2 * j + 1])) == HiddenClass::Closed;
            if (closed) continue;
            uint8_t value = 2;
            for (int j = 0; j < 3; ++j) {
                const int32_t nx = x + far[2 * j], ny = y + far[2 * j + 1], n = s.tile(nx, ny);
                const HiddenClass c = s.classify(n);
                if (c == HiddenClass::Closed || (c == HiddenClass::Open && s.rises(nx, ny, n))) {
                    value = 1;
                    break;
                }
            }
            *mark = value;
        }
    }

    // Bord du losange : la case, sa voisine (proche) à 0 ; ses deux voisines (éloignées) plafonnées à 1.
    const int32_t near_step = i32(cpu, table + 8) + 228 * i32(cpu, table + 12);
    const int32_t far_step = i32(cpu, table) + 228 * i32(cpu, table + 4);
    const auto edge = [&](int32_t e) {
        const auto at = [&](int32_t k) { return cpu.host(kTileHidden + static_cast<uint32_t>(k)); };
        *at(e) = 0;
        *at(e + near_step) = 0;
        if (uint8_t* p = at(e + far_step); *p > 1) *p = 1;
        if (uint8_t* p = at(e + far_step + near_step); *p > 1) *p = 1;
    };
    const auto read = [&](uint32_t address) { return i32(cpu, address); };
    switch (orientation) {
        case 0: {
            if (read(kDiamondX) > read(kDiamondRight)) return static_cast<uint32_t>(read(kDiamondTop));
            int32_t row = 228 * read(kDiamondTop);
            for (int32_t col = read(kDiamondX); col <= read(kDiamondRight); ++col, row -= 228) edge(row + col);
            return static_cast<uint32_t>(read(kDiamondRight));
        }
        case 2: {
            if (read(kDiamondLeft) > read(kDiamondX)) return static_cast<uint32_t>(read(kDiamondX));
            int32_t row = 228 * read(kDiamondY);
            for (int32_t col = read(kDiamondLeft); col <= read(kDiamondX); ++col, row += 228) edge(row + col);
            return static_cast<uint32_t>(read(kDiamondX));
        }
        case 4: {
            if (read(kDiamondLeft) > read(kDiamondX)) return static_cast<uint32_t>(read(kDiamondY));
            int32_t row = 228 * read(kDiamondY);
            for (int32_t col = read(kDiamondLeft); col <= read(kDiamondX); ++col, row -= 228) edge(row + col);
            return static_cast<uint32_t>(read(kDiamondX));
        }
        default: {
            if (read(kDiamondX) > read(kDiamondRight)) return static_cast<uint32_t>(read(kDiamondRight));
            int32_t row = 228 * read(kDiamondLeftY);
            for (int32_t col = read(kDiamondX); col <= read(kDiamondRight); ++col, row += 228) edge(row + col);
            return static_cast<uint32_t>(read(kDiamondRight));
        }
    }
}

// Code dont dépend mark_hidden : FUN_00448990 et ses tables de sauts ; le début de FUN_005349d0,
// FUN_00534a00 et FUN_0053c200 jusqu'à leur retour quand le type n'a pas de parties. FUN_005344a0
// et FUN_0053c2c0 sont soit d'origine (même empreinte), soit déjà remplacées par
// install_native_buildings, qui les a vérifiées (composites_known).
constexpr uint32_t kMarkHiddenRanges[][2] = {{kMarkHidden, kMarkHiddenEnd},
                                             {0x005349D0, 0x005349E3},
                                             {0x00534A00, 0x00534A17},
                                             {0x0053C200, 0x0053C22E},
                                             {0x0053C26D, 0x0053C276}};
constexpr uint32_t kCompositeTestRanges[][2] = {{0x0053C2C0, 0x0053C2E3}, {0x005344A0, 0x005344BD}};
constexpr uint64_t kMarkHiddenHash = 0x8A78591C36A9B584ull, kCompositeTestHash = 0xAE029C10145B2FF6ull;

template <size_t N>
uint64_t fingerprint(Cpu& cpu, const uint32_t (&ranges)[N][2]) {
    uint64_t hash = 0xCBF29CE484222325ull;
    for (const auto& r : ranges)
        for (uint32_t a = r[0]; a < r[1]; ++a) hash = (hash ^ *cpu.host(a)) * 0x100000001B3ull;
    return hash;
}

bool mark_hidden_known(Cpu& cpu) {
    return fingerprint(cpu, kMarkHiddenRanges) == kMarkHiddenHash &&
           (composites_known() || fingerprint(cpu, kCompositeTestRanges) == kCompositeTestHash);
}

struct Replacement {
    uint32_t address, end;
    uint64_t hash;
    uint32_t (*fn)(Cpu&);  // nul : code vérifié, dont dépend une autre réécriture, laissé à l'original
};

constexpr Replacement kReplacements[] = {
    {kRandomNext, kRandomNextEnd, 0xC9FF4B6F41258CC9ull, random_next},
    {kInPlayArea, kInPlayAreaEnd, 0x5CB83714115FC874ull, nullptr},
    {kNearPlayEdge, kNearPlayEdgeEnd, 0xEA0DD650ED256EF8ull, nullptr},
    {kCountNeighbours, kCountNeighboursEnd, 0xC60CABF5237BECCFull, count_neighbours},
    {kAreaHasMarker, kAreaHasMarkerEnd, 0x4913E2834F326D44ull, area_has_marker},
    {kAreaBuildable, kAreaBuildableEnd, 0xE0F3CA6B096803E2ull, area_buildable},
};

}  // namespace

int install_native_terrain(Process& p) {
    Cpu& cpu = p.cpu();
    // FUN_004a0dc0 appelle FUN_00496080, qui appelle FUN_00496010 : sa version native suppose les
    // deux autres conformes, d'où une vérification de toutes avant d'en remplacer une.
    for (const Replacement& r : kReplacements)
        if (fingerprint(cpu, r.address, r.end) != r.hash) return 0;
    int installed = 0;
    for (const Replacement& r : kReplacements)
        if (r.fn) {
            cpu.replace_function(r.address, 0, r.fn);
            ++installed;
        }
    if (mark_hidden_known(cpu)) {  // utilise FUN_00496010 native, vérifiée ci-dessus
        cpu.add_fast_path(kMarkHidden, 0, 6, mark_hidden);  // « SUB ESP,0xF8 » déplacé
        ++installed;
    }
    return installed;
}

}  // namespace zeus::win32
