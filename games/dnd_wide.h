// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 cps2recomp contributors. Part of cps2recomp.
//
// D&D stage rendering and horizontal gameplay limits. All view data is rebuilt before each frame.
#pragma once
#include <algorithm>
#include "game.h"
#include "lift.h"
#include "machine.h"
namespace cps2recomp::dnd {
struct Plane {
    uint32_t painter, layouts, blocks, banks;
    int stride, bias, bankShift, bankCount;
};
struct Stage {
    uint32_t scene;
    Plane planes[2];
    int horizonScene, horizonEnd;
    uint32_t cameraLimits;
};

inline int Side() {
    switch (FeatureValue("stage_view")) {
    case 1: return 64;
    case 2: return 144;
    default: return 0;
    }
}

inline uint16_t Word(uint32_t address) {
    if (address + 1u >= ProgramSize()) return 0;
    const auto *p = Program(address);
    return uint16_t(p[0] << 8 | p[1]);
}
inline uint32_t Pointer(uint32_t address, bool pcRelative) {
    if (address + 3u >= ProgramSize()) return 0;
    const auto *p = pcRelative ? ProgramOpcodes(address) : Program(address);
    return (uint32_t(p[1]) << 16) | (p[2] << 8) | p[3];
}

// The board's maps wrap at 64 tiles. Choose the corresponding unwrapped
// coordinate nearest the camera centre, even while crossing column 63.
inline int Unwrap(int index, int centre) {
    return centre + ((index - centre + 32) & 63) - 32;
}

struct View {
    Plane plane;
    uint32_t table;
    int centreX, centreY;
};
inline View views[2];
inline int margin, shift, leftExtra, rightExtra;
inline bool live;
inline Machine *board;
inline bool tower;
inline int scene;
inline bool ship, lift, raft, canopy;
inline void LowWord(uint32_t &reg, int value) {
    reg = (reg & 0xffff0000u) | uint16_t(value);
}

// Watches execute immediately before the original comparisons, retaining the
// arcade's 32-pixel player inset, block timing, collision and vertical limits.
template<bool Right> bool PlayerEdge(M68K &c) {
    if (live) LowWord(c.d[0], int16_t(c.d[0]) + (Right ? rightExtra : -leftExtra));
    return false;
}
// Input to a horizontal visibility comparison only. Leave real coordinates,
// Y rejection, clipping flags and the game-controlled sprite list intact.
template<int Reg> bool Admit(M68K &c) {
    const int x = int16_t(c.d[Reg]);
    if (live && x >= -leftExtra - 32 && x < 384 + rightExtra + 32 && (x < 0 || x >= 384))
        LowWord(c.d[Reg], 192);
    return false;
}
inline uint32_t Cell(int layer, int col, int row) {
    const int n = 32 >> layer;
    const uint32_t base = (board->cpsA[1+layer] * 256u) & 0x3c000;
    const unsigned pos = base + 4 * (((col & 63) * n) + (row & (n-1)) + ((row & 63) / n) * n * 64);
    if (pos + 3 >= board->videoRam.size()) return 0;
    const auto *v = &board->videoRam[pos];
    return (uint32_t(v[0]) << 24) | (v[1] << 16) | (v[2] << 8) | v[3];
}

inline bool Tile(int layer, int column, int row, int at, uint16_t &code, uint16_t &attr) {
    const int size = 8 << layer;
    const int left = margin + (layer ? shift : 0);
    // On the line-scrolled airship the blank cells above the clouds are
    // normally hidden by the status bar, including the partial edge tiles.
    if (layer == 1 && ship && row < 48) {
        code = 0x1811;
        attr = 0x2300;
        return true;
    }
    if (at + size > left && at < left + Video::kWidth) return false;
    if (layer == 0) {
        // The 512-pixel text plane otherwise repeats the life and item panels.
        code = 0x20;
        attr = 0;
        // Full-screen flash/wipe sheets share the text plane. Read the live
        // ring, including palette changes, instead of suppressing the effect.
        const int first = ((board->cpsA[6] + 64) >> 3) & 63;
        const uint32_t edge = Cell(0, first + (at < left ? 0 : 47), row);
        if ((edge >> 16) != 0x20 && edge == Cell(0, first + 6, row) &&
            edge == Cell(0, first + 24, row) && edge == Cell(0, first + 41, row)) {
            code = edge >> 16;
            attr = uint16_t(edge);
        }
        return true;
    }
    // The ship's cloud layer uses line scroll. The lift and the raft have
    // animated repeating walls/water. Their live rings, not the placeholder
    // blocks in the level tables, contain the current animation.
    if ((layer == 1 && ship && row < 56) || (layer == 2 && (lift || raft))) return false;
    const View &v = views[layer - 1];
    const Plane &p = v.plane;
    if (!v.table || p.stride <= 0 || p.stride > 256) return false;
    const int n = 256 / size;
    int x = Unwrap(column, v.centreX);
    // A two-block distant sky is only 512 pixels across. Continue that
    // backdrop at its outer edges using the CPS tile flip bit. Never apply
    // this to the playfield, the actors, the HUD or the finished picture.
    const int y = Unwrap(row, v.centreY);
    const int span = p.stride * n;
    const bool flip = layer == 2 && (x < 0 || x >= span);
    if (flip) x = x < 0 ? ~x : 2 * span - 1 - x;
    if (x < 0 || x >= span || y < 0 || y >= 64) {
        code = p.bias;
        attr = 0;
        return true;
    }
    // Each scene points at the bottom row of 256x256 blocks. Higher rows
    // precede it. The far plane can have a repeating two-block horizon.
    const int bx = x >> (layer == 1 ? 4 : 3);
    const int by = (y >> (layer == 1 ? 4 : 3)) - (64 / n - 1);
    const int64_t ref = int64_t(v.table) + 2 * (by * p.stride + bx);
    if (ref < 0 || ref + 1 >= ProgramSize()) return false;
    const unsigned block = Word(uint32_t(ref));
    const unsigned offset = block * n * n * 4;
    const unsigned bank = offset >> p.bankShift;
    if (bank >= unsigned(p.bankCount)) return false;
    const uint32_t set = Pointer(p.banks + 4 * bank, false);
    if (!set || set >= ProgramSize()) return false;
    // Column-major 2x2 metatiles, then TL, BL, TR, BR pairs of code and attribute.
    const int u = x & (n - 1), w = y & (n - 1);
    const uint32_t meta = p.blocks + offset / 8 + (u / 2) * n + (w / 2) * 2;
    if (meta + 1 >= ProgramSize()) return false;
    const uint32_t tile = set + 16 * Word(meta) + 8 * (u & 1) + 4 * (w & 1);
    if (tile + 3 >= ProgramSize()) return false;
    code = uint16_t(p.bias + Word(tile));
    attr = Word(tile + 2) ^ (flip ? 0x20 : 0);
    // The alternate column writer at 02F704 derives the tile from the
    // material bits instead of the ordinary graphics index.
    if (!tower && layer == 1 && Ram8(0xff8037)) {
        attr &= 0xff80;
        const int material = attr >> 7;
        code = (material & 64 ? 0x1d80 : 0x1bc0) + material;
    }
    return true;
}

// Terrain is stored in attribute bits of the 16px plane. The board only
// refreshes a strip around the old viewport. Query layout data beyond it.
inline bool Floor(M68K &c) {
    if (!live) return false;
    const int x = int16_t(c.d[0]), y = int16_t(c.d[1]);
    const int dx = x - int16_t(Ram16(views[0].plane.painter + 8));
    if (dx >= 0 && dx < 384) return false;
    if (dx < -leftExtra-32 || dx >= 416+rightExtra) return false;
    uint16_t code, attr;
    if (Tile(1, (x >> 4) & 63, (~(y >> 4)) & 63, -64, code, attr))
        LowWord(c.d[2], tower ? attr >> 8 : attr);
    return false;
}

// Mystara's diagonal wipe is a 12-piece sloped edge followed by 516 solid
// sprites. Retile the latched copy at the wider width. Scale its travel so
// the last column closes on the same frame, without changing the game's RAM.
inline void Wipe(uint16_t *list, int &last) {
    const int begin = last - 527 * 4;
    if (begin < 0 || list[last+2] != 0xc000 || list[last+3] != 14) return;
    for (int i = 0; i < 12; ++i) {
        auto *o = list + begin + 4*i;
        if (o[2] != 0xd2cd || o[3] != 0x10e || (o[0] & 1023) != 416-i*32) return;
    }
    const int width = 384 + margin * 2;
    if (begin + (width / 32) * 31 * 4 > 4096 || width % 32) return;
    const int y = ((list[begin + 45] + 512) & 1023) - 512;
    const int top = 240 + (y - 240) * (224 + width / 2) / 416;
    last = begin - 4;
    auto emit = [&](int x, int sy, uint16_t tile, uint16_t attr) {
        auto *out = list + (last += 4);
        out[0] = 0xc000 | ((x + 64 - margin) & 1023);
        out[1] = 0x2000 | (sy & 1023);
        out[2] = tile;
        out[3] = attr;
    };
    for (int x = 0; x < width; x += 32) {
        const int edge = top + x/2;
        if (edge > 0 && edge < 240) emit(x, edge, 0xd2cd, 0x10e);
        for (int sy = std::max(1, edge + 16); sy < 240; sy += 16) {
            emit(x, sy, 0xc000, 14);
            emit(x+16, sy, 0xc000, 14);
        }
    }
}

inline void Scenery(uint16_t *list, int &last) {
    Wipe(list, last);
    // The mushroom bridge sky is a row of low-priority objects. The game
    // supplies one period and part of the next, starting at hardware x=64.
    // Insert the missing periods behind the originals, never copy actors.
    if (!canopy || last < 64*4 || list[10] != 0xc5ab || list[64*4+2] != 0xc5ab) return;
    const int width = 384 + 2 * margin;
    const int extra = (2*62 + (width + 15)/16)*4;
    if (last + extra > 4092) return;
    for (int i = 2*4; i < 64*4; i += 4) {
        if ((list[i] >> 13) != 1 || (list[i+3] & 31) != 29) return;
    }
    std::copy_backward(list, list + last + 4, list + last + 4 + extra);
    last += extra;
    auto *sky = list + extra;
    auto *out = list;
    for (int x = 0; x < width; x += 16) {
        *out++ = 0x2000 | ((64 + x - margin - shift) & 1023);
        *out++ = sky[9] - 16;
        *out++ = 0xc59c;
        *out++ = 29;
    }
    for (int delta : {-384, 384}) {
        for (int i = 2*4; i < 64*4; i += 4) {
            *out++ = 0x2000 | ((sky[i] + delta) & 1023);
            *out++ = sky[i+1];
            *out++ = sky[i+2];
            *out++ = sky[i+3];
        }
    }
}

inline void Draw(Machine &m, bool playing, bool controlled, const Stage &stage) {
    auto &wide = m.video.wide;
    wide = {};
    if (m.video.objectsTaken == Scenery) m.video.objectsTaken = nullptr;
    live = false;
    if (!playing || m.testSwitch || !Side()) return;
    board = &m;
    tower = stage.horizonScene == 0;
    scene = Ram8(stage.scene);
    if (scene >= (tower ? 75 : 115)) return;
    live = controlled;
    // At the ends of a level, reveal the rest on the other side. Only move
    // the scenery and objects. The text plane remains centred in the window.
    const uint32_t near = stage.planes[0].painter;
    const bool alternate = !tower && Ram8(0xff8036);
    const int x = int16_t(Ram16(stage.planes[alternate ? 1 : 0].painter + 8));
    // The painter's +34 can be shortened by a wave lock. Use the level's
    // physical extent for the viewport, without opening the camera lock.
    int last = int(Word(stage.cameraLimits + scene*2));
    const int first = tower && scene == 13 ? 192 : 0;
    ship = !tower && (scene == 11 || scene == 94);
    lift = !tower && (scene == 4 || scene == 91);
    raft = !tower && (scene == 12 || scene == 101);
    canopy = !tower && (scene == 5 || scene == 96 || scene == 103);
    if (!tower) {
        // The last entry in each row terminates the layout. Several rooms
        // also share a wider map with separate shots beyond their walls.
        const int blocks = Ram16(near + 0x40) - 1;
        if (!alternate && !lift) last = std::min(last, blocks * 256 - 384);
        if (scene == 22 || scene == 100 || scene == 26 || scene == 93) last = 0;
    }
    last = std::max(x, last);
    margin = std::min(Side(), std::max(0, (last - first) / 2));
    if (!margin) {
        live = false;
        return;
    }
    wide.side = margin;
    wide.tile = Tile;
    if (!tower && !m.video.objectsTaken) m.video.objectsTaken = Scenery;
    int room = last - x;
    if (scene == stage.horizonScene) {
        const int farLeft = int16_t(m.cpsA[10]) + Video::kFirstColumn;
        room = std::min(room, stage.horizonEnd - farLeft - Video::kWidth);
    }
    shift = std::clamp(margin - room, 0, margin) - std::clamp(margin + first - x, 0, margin);
    // Tower's cabin scrolls up to two pixels between the painter's
    // position and the latched raster. Keep both edges inside the cabin.
    if (tower && scene == 24 && last >= 2*margin + 4)
        shift = std::clamp(shift, margin - room + 2, x - margin - 2);
    leftExtra = std::clamp(margin + shift, 0, std::max(0, x - first));
    rightExtra = std::clamp(margin - shift, 0, std::max(0, last - x));
    wide.scroll[1] = wide.scroll[2] = shift;
    wide.object = [](uint32_t code, uint16_t attr, int) {
        if (!tower && ((code == 0x1c000 && attr == 14) || (code == 0x1d2cd && attr == 0x10e) ||
                       ((code == 0x11ae0 || code == 0x11a90) && attr == 0xa0c))) return 0;
        return shift;
    };
    for (int i = 0; i < 2; ++i) {
        auto &v = views[i];
        v.plane = stage.planes[i];
        auto &p = v.plane;
        v.table = Pointer(p.layouts + 4 * scene, true);
        if (!p.stride) p.stride = Ram16(p.painter + 0x40);
        const int size = 16 << i;
        v.centreX = (int16_t(Ram16(p.painter + 8)) + 192) / size;
        v.centreY = (64 * size - 256 - int16_t(Ram16(p.painter + 12)) + 128) / size;
    }
}

inline void Register(Game &game) {
    // Player limits affect simulation, so all clients must use the host's stage view.
    game.features.push_back({"stage_view", "Display", "Stage view",
                             "Widen the stage and movement range where the map allows.",
                             kFeatureOwn | kFeatureMatch, {"4:3", "16:9", "21:9"}});
    game.widestPicture = [] { return Video::kWidth + 2 * Side(); };
}
} // namespace cps2recomp::dnd
