#include "fat_internal.h"

#include <stddef.h>

/* Shared by every FAT routine; see fat12.h for the two-buffer rule. */
static uint8_t fat_scratch[SS_FAT_SECTOR_BYTES] __attribute__((aligned(4)));
static uint8_t data_scratch[SS_FAT_SECTOR_BYTES] __attribute__((aligned(4)));

uint8_t* ss_fat_data_scratch(void) { return data_scratch; }

static uint16_t le16(const uint8_t* p) {
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t le32(const uint8_t* p) {
    return (uint32_t)le16(p) | ((uint32_t)le16(p + 2) << 16);
}

int ss_fat12_mount(SSFat12* v, SSFat12ReadSector read, void* context,
                   uint32_t available) {
    uint8_t* sector = ss_fat_data_scratch();
    if (!v || !read || !available || read(context, 0, sector) != 0 ||
        sector[510] != 0x55 || sector[511] != 0xaa)
        return -1;
    uint32_t bps = le16(sector + 11);
    if (bps != 512 && bps != 1024) return -1;
    uint32_t reserved = le16(sector + 14), fats = sector[16];
    uint32_t entries = le16(sector + 17), fat_size = le16(sector + 22);
    uint32_t total = le16(sector + 19);
    if (!total) total = le32(sector + 32);
    uint32_t spc = sector[13];
    if (!reserved || !fats || !entries || !fat_size || !total ||
        total > available || !spc || spc > 128 || (spc & (spc - 1)))
        return -1;
    uint32_t root = reserved + fats * fat_size;
    uint32_t data = root + (entries * 32u + bps - 1u) / bps;
    if (data >= total) return -1;
    uint32_t clusters = (total - data) / spc;
    uint32_t bits = clusters < 4085u ? 12u : 16u;
    uint32_t fat_bytes = bits == 12u ? ((clusters + 2u) * 3u + 1u) / 2u
                                     : (clusters + 2u) * 2u;
    if (!clusters || clusters >= 65525u || fat_bytes > fat_size * bps)
        return -1;
    v->read_sector = read;
    v->context = context;
    v->total_sectors = total;
    v->fat_start = reserved;
    v->root_start = root;
    v->data_start = data;
    v->fat_sectors = (uint16_t)fat_size;
    v->root_entries = (uint16_t)entries;
    v->cluster_count = (uint16_t)clusters;
    v->sector_size = (uint16_t)bps;
    v->sectors_per_cluster = (uint8_t)spc;
    v->fat_bits = (uint8_t)bits;
    v->fat_count = (uint8_t)fats;
    v->human68k = 0;
    v->fat_big_endian = 0;
    return 0;
}

static int short_name(const char* name, uint8_t out[11]) {
    if (!name) return -1;
    for (unsigned i = 0; i < 11; i++) out[i] = ' ';
    unsigned base = 0, ext = 0;
    int dot = 0;
    for (; *name; name++) {
        unsigned char c = (unsigned char)*name;
        if (c == '.') {
            if (dot || !base) return -1;
            dot = 1;
            continue;
        }
        if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '_' || c == '-'))
            return -1;
        if (dot) {
            if (ext == 3) return -1;
            out[8 + ext++] = c;
        } else {
            if (base == 8) return -1;
            out[base++] = c;
        }
    }
    return base && (!dot || ext) ? 0 : -1;
}

static int load_fat(SSFatCursor* cursor, uint32_t index) {
    SSFat12* v = cursor->volume;
    if (index >= v->fat_sectors) return -1;
    if (index == cursor->loaded) return 0;
    cursor->loaded = UINT32_MAX;
    if (v->read_sector(v->context, v->fat_start + index, fat_scratch)) return -1;
    cursor->loaded = index;
    return 0;
}

int ss_fat_next(SSFatCursor* cursor, uint16_t cluster, uint16_t* next) {
    SSFat12* v = cursor->volume;
    uint32_t pos = v->fat_bits == 12 ? cluster + cluster / 2u : cluster * 2u;
    uint32_t index = ss_fat_sector_index(v, pos);
    uint32_t offset = pos & (v->sector_size - 1u);
    if (load_fat(cursor, index)) return -1;
    /* Packed FAT12 entries may straddle sectors. Save the low byte before
     * replacing the scratch contents. */
    uint16_t value = fat_scratch[offset];
    if (++offset == v->sector_size) {
        if (load_fat(cursor, index + 1u)) return -1;
        offset = 0;
    }
    value |= (uint16_t)fat_scratch[offset] << 8;
    if (v->fat_bits == 12)
        value = (cluster & 1u) ? value >> 4 : value & 0xfffu;
    else if (v->fat_big_endian)
        value = (uint16_t)((value << 8) | (value >> 8));
    *next = value;
    return 0;
}

/* Human68k uses FAT1 only. Keep writes synchronous and discard the tag
 * on failure: a subsequent rollback must see the actual disk contents. */
int ss_fat_set16(SSFatCursor* cursor, SSFatWriteSector write, uint16_t cluster,
                 uint16_t value) {
    SSFat12* v = cursor->volume;
    uint32_t pos = (uint32_t)cluster * 2u;
    uint32_t index = ss_fat_sector_index(v, pos);
    uint32_t offset = pos & (v->sector_size - 1u);
    if (load_fat(cursor, index)) return -1;
    fat_scratch[offset] = (uint8_t)(v->fat_big_endian ? value >> 8 : value);
    fat_scratch[offset + 1] = (uint8_t)(v->fat_big_endian ? value : value >> 8);
    if (write(v->context, v->fat_start + index, fat_scratch)) {
        cursor->loaded = UINT32_MAX;
        return -1;
    }
    return 0;
}

/* Human68k preserves the case a file was created with and its own lookups
 * are case-insensitive, so match stored 8.3 names case-insensitively.
 * SSOS-9 always stores names it creates uppercase.
 *
 * Human68k 3.02 puts the long-name suffix in bytes 0x0C-0x15, even
 * when just one byte follows the eight-byte base name. Accept legacy
 * low-valued metadata in 0x0C-0x0D, but reject name bytes there or any
 * nonzero byte in the rest of the suffix field. */
static uint8_t up_ascii(uint8_t c) {
    return (c >= 'a' && c <= 'z') ? (uint8_t)(c - ('a' - 'A')) : c;
}

static int entry_matches(const SSFat12* v, const uint8_t* entry,
                         const uint8_t* wanted) {
    if (entry[11] & 0x08) return 0; /* volume label or LFN */
    for (unsigned i = 0; i < 11; i++)
        if (up_ascii(entry[i]) != wanted[i]) return 0;
    if (!v->human68k) return 1;
    if (entry[12] >= 0x20u || entry[13] >= 0x20u) return 0;
    for (unsigned i = 14; i < 22; i++)
        if (entry[i]) return 0;
    return 1;
}

static int valid_dir_cluster(const SSFat12* v, uint16_t cluster) {
    return cluster >= 2 && cluster < v->cluster_count + 2u && cluster < 0xfff0u;
}

/* Inserting at the final slot of a sector moves the end marker into the
 * next sector, which may be in a non-contiguous directory cluster. */
static int locate_next_sector(SSFatCursor* cursor, uint16_t cluster,
                              int more_in_span, SSFatLocation* loc) {
    if (more_in_span) {
        loc->next_sector = loc->sector + 1u;
    } else {
        if (!cluster) return 0; /* fixed root exhausted */
        uint16_t next;
        if (ss_fat_next(cursor, cluster, &next)) return -1;
        if (next >= 0xfff8u) return 0;
        if (next == cluster || !valid_dir_cluster(cursor->volume, next)) return -1;
        loc->next_sector = ss_fat_cluster_start(cursor->volume, next);
    }
    loc->has_next_sector = 1;
    return 0;
}

/* Search one component. Prefer a match over the first deleted slot. The
 * fixed root is one span; each subdirectory cluster is a separate span. */
static int scan_directory(SSFat12* v, uint16_t directory, SSFatLocation* loc) {
    SSFatCursor cursor = ss_fat_cursor(v);
    uint16_t cluster = directory;
    int have_free = 0;
    uint32_t spans = directory ? v->cluster_count : 1u;
    for (uint32_t n = 0; n < spans; n++) {
        if (directory && !valid_dir_cluster(v, cluster)) return -1;
        uint32_t sector = directory ? ss_fat_cluster_start(v, cluster) : v->root_start;
        uint32_t remaining = directory
            ? (uint32_t)v->sectors_per_cluster * (v->sector_size / 32u)
            : v->root_entries;
        for (; remaining; sector++) {
            if (sector >= v->total_sectors ||
                v->read_sector(v->context, sector, data_scratch)) return -1;
            for (unsigned off = 0; off < v->sector_size && remaining;
                 off += 32, remaining--) {
                const uint8_t* entry = data_scratch + off;
                if (entry[0] == 0xe5) {
                    if (!have_free) {
                        loc->sector = sector;
                        loc->offset = (uint16_t)off;
                        have_free = 1;
                    }
                    continue;
                }
                if (!entry[0]) {
                    if (have_free) return 0;
                    loc->sector = sector;
                    loc->offset = (uint16_t)off;
                    loc->was_end = 1;
                    if (off + 32u < v->sector_size) return 0;
                    return locate_next_sector(&cursor, cluster, remaining > 1, loc);
                }
                if (!entry_matches(v, entry, loc->name)) continue;
                loc->sector = sector;
                loc->offset = (uint16_t)off;
                loc->found = 1;
                for (unsigned j = 0; j < 32; j++) loc->entry[j] = entry[j];
                return 0;
            }
        }
        if (!directory) break;
        if (ss_fat_next(&cursor, cluster, &cluster)) return -1;
        if (cluster >= 0xfff8u) break;
    }
    return have_free ? 0 : -1;
}

int ss_fat_locate(SSFat12* v, const char* path, SSFatLocation* loc) {
    if (!v || !v->read_sector || !path || !loc) return -1;
    if (v->human68k && up_ascii(path[0]) == 'A' && path[1] == ':') path += 2;
    if (v->human68k && (*path == '\\' || *path == '/')) path++;
    uint16_t directory = 0;
    for (unsigned depth = 0; depth < 16; depth++) {
        char component[13];
        unsigned len = 0;
        while (*path && *path != '\\' && *path != '/') {
            if (len + 1 >= sizeof(component)) return -1;
            component[len++] = *path++;
        }
        component[len] = 0;
        SSFatLocation match = {0};
        if (short_name(component, match.name)) return -1;
        int more = *path != 0;
        if (more && (!v->human68k || !*++path)) return -1;
        if (scan_directory(v, directory, &match)) return -1;
        if (!more) {
            if (match.found && (match.entry[11] & 0x10)) return -1;
            *loc = match;
            return 0;
        }
        if (!match.found || !(match.entry[11] & 0x10)) return -1;
        directory = le16(match.entry + 26);
    }
    return -1;
}

/* Validate the complete chain before publishing the reader. A deterministic
 * chain reaching EOC at exactly the expected length cannot contain a cycle. */
int ss_fat_open_entry(SSFat12* v, const uint8_t* entry, SSFat12File* file) {
    uint32_t size = le32(entry + 28);
    uint16_t first = le16(entry + 26);
    uint32_t bytes = (uint32_t)v->sectors_per_cluster * v->sector_size;
    uint32_t needed = size ? 1u + (size - 1u) / bytes : 0;
    /* Human68k also permits an allocated cluster for an empty file. */
    if (!size && v->human68k && first) needed = 1;
    if (needed > v->cluster_count) return -1;

    SSFatCursor cursor = ss_fat_cursor(v);
    uint16_t reserved = v->fat_bits == 12 ? 0xff0u : 0xfff0u;
    uint16_t eoc = v->fat_bits == 12 ? 0xff8u : 0xfff8u;
    uint16_t current = first;
    for (uint32_t n = 0; n < needed; n++) {
        if (current < 2 || current >= v->cluster_count + 2u ||
            current >= reserved || ss_fat_next(&cursor, current, &current))
            return -1;
    }
    if (needed && current < eoc) return -1;
    *file = (SSFat12File){.volume = v, .size = size, .cursor_cluster = first};
    return 0;
}

/* Generic BPB floppies use an exact 8.3 root match, without Human68k
 * case folding, suffix metadata or subdirectories. */
static int open_root(SSFat12* v, const char* name, SSFat12File* file) {
    uint8_t expected[11];
    if (short_name(name, expected)) return -1;
    uint32_t remaining = v->root_entries;
    for (uint32_t sector = v->root_start; remaining; sector++) {
        if (v->read_sector(v->context, sector, data_scratch)) return -1;
        for (unsigned off = 0; off < v->sector_size && remaining;
             off += 32, remaining--) {
            const uint8_t* entry = data_scratch + off;
            if (!entry[0]) return -1;
            if (entry[0] == 0xe5 || (entry[11] & 0x18u)) continue;
            unsigned j = 0;
            while (j < 11 && entry[j] == expected[j]) j++;
            if (j == 11) return ss_fat_open_entry(v, entry, file);
        }
    }
    return -1;
}

int ss_fat12_open(SSFat12* v, const char* name, SSFat12File* file) {
    if (!v || !v->read_sector || !file) return -1;
    if (!v->human68k) return open_root(v, name, file);
    SSFatLocation loc;
    if (ss_fat_locate(v, name, &loc) || !loc.found) return -1;
    return ss_fat_open_entry(v, loc.entry, file);
}

int32_t ss_fat12_read(void* context, uint8_t* out, uint32_t size) {
    SSFat12File* file = context;
    uint8_t* sector = ss_fat_data_scratch();
    if (!file || !file->volume || (!out && size)) return -1;
    SSFat12* v = file->volume;
    if (file->offset > file->size) return -1;
    if (size > file->size - file->offset) size = file->size - file->offset;
    if (!size) return 0;
    SSFatCursor cursor = ss_fat_cursor(v);
    uint32_t done = 0;
    uint32_t cluster_bytes = (uint32_t)v->sectors_per_cluster * v->sector_size;
    uint16_t cluster = file->cursor_cluster;
    uint32_t cluster_index = file->cursor_index;
    uint32_t target_index = file->offset / cluster_bytes;
    uint32_t within = file->offset & (cluster_bytes - 1u);
    while (done < size) {
        if (target_index >= v->cluster_count || target_index < cluster_index) return -1;
        while (cluster_index < target_index) {
            if (cluster < 2 || cluster >= v->cluster_count + 2u ||
                ss_fat_next(&cursor, cluster, &cluster)) return -1;
            cluster_index++;
        }
        if (cluster < 2 || cluster >= v->cluster_count + 2u) return -1;
        uint32_t offset = within & (v->sector_size - 1u);
        uint32_t logical = ss_fat_cluster_start(v, cluster) + ss_fat_sector_index(v, within);
        if (logical >= v->total_sectors || v->read_sector(v->context, logical, sector)) return -1;
        uint32_t count = v->sector_size - offset;
        if (count > size - done) count = size - done;
        for (uint32_t i = 0; i < count; i++) out[done + i] = sector[offset + i];
        done += count;
        within += count;
        if (within == cluster_bytes) {
            within = 0;
            target_index++;
        }
    }
    /* Publish the last cluster actually read only after the whole call succeeds. */
    file->offset += done;
    file->cursor_cluster = cluster;
    file->cursor_index = (uint16_t)cluster_index;
    return (int32_t)done;
}
