#include "scsi_volume.h"
#include "../app/cli_console.h"

#include <limits.h>
#include <stddef.h>

SSScsiVolume ss_system_scsi_volume;

#define SS_FILE_HANDLES 16u
#define SS_FILE_FD_FIRST 3u
#define SS_FILE_FD_LIMIT 11u

_Static_assert(SS_FILE_FD_LIMIT <= sizeof(unsigned) * CHAR_BIT, "fd mask too small");

typedef struct {
    union {
        SSFat12File file;
        SSFat16Writer writer;
    };
    uint32_t owner; /* zero marks a free slot */
    uint8_t fd;
    uint8_t writing;
} SSFileHandle;

static SSFileHandle handles[SS_FILE_HANDLES];

/* All table access, including the underlying open/close, holds the IOCS
 * lock. A descriptor number is local to its owner, slots are global. */
static SSFileHandle* find_handle(uint32_t owner, uint32_t fd) {
    for (unsigned i = 0; i < SS_FILE_HANDLES; i++)
        if (handles[i].owner == owner && handles[i].fd == fd) return &handles[i];
    return NULL;
}

static int32_t open_locked(uint32_t owner, const char* name, int writing,
                           int replace) {
    SSFileHandle* slot = NULL;
    unsigned used = 0;
    for (unsigned i = 0; i < SS_FILE_HANDLES; i++) {
        SSFileHandle* h = &handles[i];
        if (!h->owner && !slot) slot = h;
        if (h->owner == owner) used |= 1u << h->fd;
    }
    if (!slot) return -1;
    unsigned fd = SS_FILE_FD_FIRST;
    while (fd < SS_FILE_FD_LIMIT && (used & (1u << fd))) fd++;
    if (fd == SS_FILE_FD_LIMIT) return -1;

    SSStorage* storage = &ss_system_scsi_volume.storage;
    int status = writing ? ss_storage_writer_begin(storage, name, replace, &slot->writer)
                         : ss_storage_open_reader(storage, name, &slot->file);
    if (status) return -1;
    slot->owner = owner;
    slot->fd = (uint8_t)fd;
    slot->writing = (uint8_t)writing;
    return (int32_t)fd;
}

int32_t ss_system_open_reader(uint32_t owner, const char* name) {
    if (!owner) return -1;
    ss_iocs_lock();
    int32_t fd = open_locked(owner, name, 0, 0);
    ss_iocs_unlock();
    return fd;
}

int32_t ss_system_open_writer(uint32_t owner, const char* name, int replace) {
    if (!owner) return -1;
    ss_iocs_lock();
    int32_t fd = open_locked(owner, name, 1, replace);
    ss_iocs_unlock();
    return fd;
}

int32_t ss_system_write_fd(uint32_t owner, uint32_t fd, const uint8_t* data,
                           uint32_t size) {
    if (!owner) return -1;
    ss_iocs_lock();
    int32_t result = -1;
    SSFileHandle* h = find_handle(owner, fd);
    if (h && h->writing) {
        result = ss_storage_writer_write(&ss_system_scsi_volume.storage,
                                         &h->writer, data, size);
        if (result < 0) h->owner = 0;
    }
    ss_iocs_unlock();
    return result;
}

int32_t ss_system_read_fd(uint32_t owner, uint32_t fd, uint8_t* data, uint32_t size) {
    if (!owner) return -1;
    ss_iocs_lock();
    SSFileHandle* h = find_handle(owner, fd);
    int32_t result = h && !h->writing ? ss_fat12_read(&h->file, data, size) : -1;
    ss_iocs_unlock();
    return result;
}

/* Explicit close commits. Process teardown discards unpublished data. */
static int close_locked(SSFileHandle* h, int commit) {
    SSStorage* storage = &ss_system_scsi_volume.storage;
    int result = 0;
    if (h->writing)
        result = ss_storage_writer_end(storage, &h->writer, commit);
    else
        ss_storage_close_reader(storage, &h->file);
    h->owner = 0;
    return result;
}

int32_t ss_system_close_fd(uint32_t owner, uint32_t fd) {
    if (!owner) return -1;
    ss_iocs_lock();
    SSFileHandle* h = find_handle(owner, fd);
    int result = h ? close_locked(h, 1) : -1;
    ss_iocs_unlock();
    return result;
}

void ss_system_close_process_files(uint32_t owner) {
    if (!owner) return;
    ss_iocs_lock();
    for (unsigned i = 0; i < SS_FILE_HANDLES; i++)
        if (handles[i].owner == owner) (void)close_locked(&handles[i], 0);
    ss_iocs_unlock();
}

int32_t ss_system_file_load(const char* name, uint8_t* data, uint32_t capacity) {
    ss_iocs_lock();
    int32_t result = ss_storage_read(&ss_system_scsi_volume.storage, name,
                                     data, capacity);
    ss_iocs_unlock();
    return result;
}

int32_t ss_system_file_store(const char* name, const uint8_t* data,
                             uint32_t size, uint32_t replace) {
    ss_iocs_lock();
    int result = ss_storage_store(&ss_system_scsi_volume.storage, name, data,
                                  size, (int)replace);
    ss_iocs_unlock();
    return result == 0 ? (int32_t)size : -1;
}
