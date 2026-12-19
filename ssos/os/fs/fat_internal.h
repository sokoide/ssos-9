#ifndef SS_FAT_INTERNAL_H
#define SS_FAT_INTERNAL_H

#include "fat12.h"

/* Both mount paths accept only 512- or 1024-byte sectors. Avoid a
 * software 32-bit divide for every FAT lookup and sector transfer. */
static inline uint32_t ss_fat_sector_index(const SSFat12* v, uint32_t pos) {
    return pos >> (v->sector_size == 512u ? 9 : 10);
}

static inline uint32_t ss_fat_cluster_start(const SSFat12* v,
                                            uint16_t cluster) {
    uint16_t index = (uint16_t)(cluster - 2u);
    return v->data_start + (uint32_t)index * v->sectors_per_cluster;
}

/* One tag for the shared FAT scratch, valid only during a serialized walk.
 * Never keep a cursor across public calls or nest another FAT walk. Data
 * and directory I/O use a separate scratch buffer. */
typedef struct {
    SSFat12* volume;
    uint32_t loaded;
} SSFatCursor;

static inline SSFatCursor ss_fat_cursor(SSFat12* volume) {
    return (SSFatCursor){volume, UINT32_MAX};
}

int ss_fat_next(SSFatCursor* cursor, uint16_t cluster, uint16_t* next);
int ss_fat_set16(SSFatCursor* cursor, SSFatWriteSector write, uint16_t cluster,
                 uint16_t value);
int ss_fat_open_entry(SSFat12* volume, const uint8_t* entry, SSFat12File* file);

#endif
