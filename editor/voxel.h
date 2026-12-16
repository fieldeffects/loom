/**
 * @file editor/voxel.h
 * @brief Chunked 3-D voxel world — the editor's authoritative field storage.
 *
 * C23 port of the Larvae engine's voxel world (src/voxel/voxel_world.hpp),
 * following AGENTS.md section 4: the world is a sparse map of 16x16x16
 * chunks; each cell stores a material id (0 = empty). Coordinate conventions:
 *
 *   - world coordinates are signed integers; negative values are handled
 *     with floor division (never truncation);
 *   - chunk_coord(pos) = floor_div(pos, 16) per axis, local_coord(pos) in
 *     [0, 16) per axis;
 *   - cell index layout inside a chunk: x + 16 * (z + 16 * y).
 *
 * Chunks are created on first write; edits mark the affected chunk (and the
 * neighbour chunk when the edit sits on a boundary face) dirty, so derived
 * data (render views, later SDF/mesh passes) can be rebuilt per region.
 * Voxel data lives here, never in ECS entities; renderers iterate the chunks
 * read-only.
 *
 * Header-only, single-translation-unit style like field/.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/** @brief Chunk edge length in voxels (AGENTS.md 4.1 working hypothesis). */
#define VOXEL_CHUNK_SIZE 16
/** @brief Voxels per chunk. */
#define VOXEL_CHUNK_VOLUME (VOXEL_CHUNK_SIZE * VOXEL_CHUNK_SIZE * VOXEL_CHUNK_SIZE)

/** @brief Integer 3-D coordinate (chunk key or world cell position). */
typedef struct {
    int32_t x, y, z;
} VoxelCoord;

/** @brief One 16^3 chunk of material ids (0 = empty) plus rebuild state. */
typedef struct {
    uint8_t material[VOXEL_CHUNK_VOLUME]; ///< Material ids, 0 = empty.
    bool    dirty;                         ///< Pending derived-data rebuild.
} VoxelChunk;

/**
 * @brief Sparse chunked voxel world.
 *
 * Chunks live in a dynamic array (stable storage — never reallocated per
 * chunk); a small open-addressing hash map maps chunk coordinates to array
 * indices. The world owns all chunks.
 */
typedef struct {
    VoxelChunk* chunks;        ///< Chunk array (chunk_count entries).
    VoxelCoord* chunk_coords;  ///< Chunk coordinate parallel to @c chunks.
    uint32_t    chunk_count;   ///< Number of allocated chunks.
    uint32_t    chunk_cap;     ///< Allocated chunk array capacity.

    /* Hash map: open addressing, linear probing, power-of-two capacity.
     * slot_used[i] == false means the slot is empty. */
    int32_t*    slot_key;      ///< 3 ints per slot (x, y, z).
    int32_t*    slot_val;      ///< Chunk array index, or -1.
    uint8_t*    slot_used;     ///< Slot occupancy.
    uint32_t    slot_cap;      ///< Power-of-two slot count.
    uint32_t    slot_count;    ///< Occupied slots.

    uint64_t    revision;      ///< Bumped on every voxel_set — lets derived
                               ///< views detect "the world changed" cheaply.
} VoxelWorld;

/** @brief Floor division (correct for negative dividends). */
[[nodiscard]] static inline int32_t voxel_floor_div(int32_t a, int32_t b) {
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}

/** @brief World cell position -> chunk coordinate. */
[[nodiscard]] static inline VoxelCoord voxel_chunk_coord(int32_t x, int32_t y, int32_t z) {
    return (VoxelCoord){ voxel_floor_div(x, VOXEL_CHUNK_SIZE),
                        voxel_floor_div(y, VOXEL_CHUNK_SIZE),
                        voxel_floor_div(z, VOXEL_CHUNK_SIZE) };
}

/** @brief World cell position -> local cell coordinate in [0, 16) per axis. */
[[nodiscard]] static inline VoxelCoord voxel_local_coord(int32_t x, int32_t y, int32_t z) {
    return (VoxelCoord){ x - voxel_floor_div(x, VOXEL_CHUNK_SIZE) * VOXEL_CHUNK_SIZE,
                         y - voxel_floor_div(y, VOXEL_CHUNK_SIZE) * VOXEL_CHUNK_SIZE,
                         z - voxel_floor_div(z, VOXEL_CHUNK_SIZE) * VOXEL_CHUNK_SIZE };
}

/** @brief Flatten local coords to a chunk array index. */
[[nodiscard]] static inline uint32_t voxel_chunk_index(int32_t lx, int32_t ly, int32_t lz) {
    return (uint32_t)lx + VOXEL_CHUNK_SIZE * ((uint32_t)lz + VOXEL_CHUNK_SIZE * (uint32_t)ly);
}

/** @brief Combine three axes into one 32-bit hash. */
[[nodiscard]] static inline uint32_t voxel_hash_coord(int32_t x, int32_t y, int32_t z) {
    uint32_t h = (uint32_t)x * 0x8da6b343u;
    h ^= (uint32_t)y * 0xd8163841u + 0x9e3779b9u;
    h ^= (uint32_t)z * 0xcb1ab8fdu + (h << 6) + (h >> 2);
    return h;
}

/** @brief Initialise an empty world. */
static inline void voxel_world_init(VoxelWorld* w) {
    memset(w, 0, sizeof(*w));
    w->slot_cap = 64;
    w->slot_key  = malloc((size_t)w->slot_cap * 3 * sizeof(int32_t));
    w->slot_val  = malloc((size_t)w->slot_cap * sizeof(int32_t));
    w->slot_used = calloc(w->slot_cap, 1);
    for (uint32_t i = 0; i < w->slot_cap; ++i) w->slot_val[i] = -1;
}

/** @brief Free all chunks and the hash map. */
static inline void voxel_world_free(VoxelWorld* w) {
    free(w->chunks);
    free(w->chunk_coords);
    free(w->slot_key);
    free(w->slot_val);
    free(w->slot_used);
    memset(w, 0, sizeof(*w));
}

/** @brief Grow and rehash the chunk-coordinate map. */
static inline void voxel_map_grow(VoxelWorld* w) {
    uint32_t new_cap = w->slot_cap * 2;
    int32_t* new_key  = malloc((size_t)new_cap * 3 * sizeof(int32_t));
    int32_t* new_val  = malloc((size_t)new_cap * sizeof(int32_t));
    uint8_t* new_used = calloc(new_cap, 1);
    for (uint32_t i = 0; i < new_cap; ++i) new_val[i] = -1;
    for (uint32_t i = 0; i < w->slot_cap; ++i) {
        if (!w->slot_used[i]) continue;
        uint32_t h = voxel_hash_coord(w->slot_key[i * 3], w->slot_key[i * 3 + 1], w->slot_key[i * 3 + 2]);
        uint32_t j = h & (new_cap - 1);
        while (new_used[j]) j = (j + 1) & (new_cap - 1);
        new_used[j] = 1;
        new_key[j * 3]     = w->slot_key[i * 3];
        new_key[j * 3 + 1] = w->slot_key[i * 3 + 1];
        new_key[j * 3 + 2] = w->slot_key[i * 3 + 2];
        new_val[j] = w->slot_val[i];
    }
    free(w->slot_key);
    free(w->slot_val);
    free(w->slot_used);
    w->slot_key = new_key;
    w->slot_val = new_val;
    w->slot_used = new_used;
    w->slot_cap = new_cap;
}

/**
 * @brief Find the chunk index for a chunk coordinate without allocating.
 * @return chunk index, or -1 if no such chunk.
 */
[[nodiscard]] static inline int32_t voxel_find_chunk(const VoxelWorld* w, VoxelCoord c) {
    if (w->slot_cap == 0) return -1;
    uint32_t j = voxel_hash_coord(c.x, c.y, c.z) & (w->slot_cap - 1);
    while (w->slot_used[j]) {
        if (w->slot_key[j * 3] == c.x && w->slot_key[j * 3 + 1] == c.y && w->slot_key[j * 3 + 2] == c.z)
            return w->slot_val[j];
        j = (j + 1) & (w->slot_cap - 1);
    }
    return -1;
}

/** @brief Mark a chunk (and boundary neighbours) dirty. */
static inline void voxel_mark_dirty(VoxelWorld* w, VoxelCoord c) {
    int32_t ci = voxel_find_chunk(w, c);
    if (ci >= 0) w->chunks[ci].dirty = true;
}

/**
 * @brief Set a cell's material (0 clears it).
 *
 * Creates the chunk on first write and marks the chunk — plus the neighbour
 * chunk when the edit is on a chunk boundary face — dirty.
 */
static inline void voxel_set(VoxelWorld* w, int32_t x, int32_t y, int32_t z, uint8_t material) {
    ++w->revision;
    VoxelCoord cc = voxel_chunk_coord(x, y, z);
    int32_t ci = voxel_find_chunk(w, cc);
    if (ci < 0) {
        if (w->chunk_count == w->chunk_cap) {
            w->chunk_cap = w->chunk_cap ? w->chunk_cap * 2 : 8;
            w->chunks       = realloc(w->chunks, (size_t)w->chunk_cap * sizeof(VoxelChunk));
            w->chunk_coords = realloc(w->chunk_coords, (size_t)w->chunk_cap * sizeof(VoxelCoord));
        }
        if ((w->slot_count + 1) * 10 >= w->slot_cap * 7) voxel_map_grow(w);
        ci = (int32_t)w->chunk_count++;
        w->chunks[ci] = (VoxelChunk){ .dirty = true };
        w->chunk_coords[ci] = cc;
        uint32_t j = voxel_hash_coord(cc.x, cc.y, cc.z) & (w->slot_cap - 1);
        while (w->slot_used[j]) j = (j + 1) & (w->slot_cap - 1);
        w->slot_used[j] = 1;
        w->slot_key[j * 3]     = cc.x;
        w->slot_key[j * 3 + 1] = cc.y;
        w->slot_key[j * 3 + 2] = cc.z;
        w->slot_val[j] = ci;
        ++w->slot_count;
    }
    VoxelCoord lc = voxel_local_coord(x, y, z);
    w->chunks[ci].material[voxel_chunk_index(lc.x, lc.y, lc.z)] = material;
    /* The edited chunk is always dirty — derived data (splat cache, later SDF
     * recompute) rebuilds per dirty region (AGENTS.md 4.3). */
    w->chunks[ci].dirty = true;

    /* Boundary edits dirty the neighbour chunk across the face, so derived
     * data that reads one cell across a boundary is rebuilt too. */
    if (lc.x == 0)                    voxel_mark_dirty(w, (VoxelCoord){ cc.x - 1, cc.y, cc.z });
    if (lc.x == VOXEL_CHUNK_SIZE - 1)  voxel_mark_dirty(w, (VoxelCoord){ cc.x + 1, cc.y, cc.z });
    if (lc.y == 0)                    voxel_mark_dirty(w, (VoxelCoord){ cc.x, cc.y - 1, cc.z });
    if (lc.y == VOXEL_CHUNK_SIZE - 1)  voxel_mark_dirty(w, (VoxelCoord){ cc.x, cc.y + 1, cc.z });
    if (lc.z == 0)                    voxel_mark_dirty(w, (VoxelCoord){ cc.x, cc.y, cc.z - 1 });
    if (lc.z == VOXEL_CHUNK_SIZE - 1)  voxel_mark_dirty(w, (VoxelCoord){ cc.x, cc.y, cc.z + 1 });
}

/**
 * @brief Get a cell's material id.
 * @return material id, 0 if empty or in an unallocated chunk.
 */
[[nodiscard]] static inline uint8_t voxel_get(const VoxelWorld* w, int32_t x, int32_t y, int32_t z) {
    int32_t ci = voxel_find_chunk(w, voxel_chunk_coord(x, y, z));
    if (ci < 0) return 0;
    VoxelCoord lc = voxel_local_coord(x, y, z);
    return w->chunks[ci].material[voxel_chunk_index(lc.x, lc.y, lc.z)];
}

/** @brief Check whether a cell is occupied. */
[[nodiscard]] static inline bool voxel_occupied(const VoxelWorld* w, int32_t x, int32_t y, int32_t z) {
    return voxel_get(w, x, y, z) != 0;
}

/** @brief Total number of occupied cells. */
[[nodiscard]] static inline uint64_t voxel_occupied_count(const VoxelWorld* w) {
    uint64_t n = 0;
    for (uint32_t c = 0; c < w->chunk_count; ++c)
        for (uint32_t i = 0; i < VOXEL_CHUNK_VOLUME; ++i)
            if (w->chunks[c].material[i]) ++n;
    return n;
}
