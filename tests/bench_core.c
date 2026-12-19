/* Host-only measurements. No IOCS display, physical disk or target timing. */
#include "../ssos/os/app/mux.h"
#include "../ssos/os/module/image.h"
#include "framework/human68k_disk.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static uint8_t data[70000];

static void measure_storage(void) {
    static uint8_t disk[HD_STORE_BYTES(320)], copy[sizeof(data)];
    SSScsiVolume volume = {0};
    hd_format(disk, 320, 0);
    assert(hd_mount(&volume, 3, 0, 0) == 0);
    for (int replace = 0; replace <= 1; replace++) {
        hd_disk.reads = hd_disk.writes = 0;
        assert(ss_storage_store(&volume.storage, "TEST/BIG.BIN", data,
                                sizeof(data), replace) == 0);
        printf("%s %uR %uW ", replace ? "replace" : "create", hd_disk.reads,
               hd_disk.writes);
        hd_disk.reads = 0;
        assert(ss_storage_read(&volume.storage, "TEST/BIG.BIN", copy,
                               sizeof(copy)) == sizeof(copy));
        assert(!memcmp(data, copy, sizeof(data)));
        printf("load %uR\n", hd_disk.reads);
    }
}

static double elapsed(clock_t start) {
    return (double)(clock() - start) / CLOCKS_PER_SEC;
}

int main(void) {
    for (unsigned i = 0; i < sizeof(data); i++) data[i] = (uint8_t)(i * 17u);
    measure_storage();

    SSMux mux;
    ss_mux_init(&mux);
    assert(ss_mux_set_rows(&mux, SS_MUX_ROWS_MAX) == 0);
    clock_t start = clock();
    for (unsigned i = 0; i < 1000000; i++)
        ss_mux_write(&mux, 0, (const uint8_t*)"abc\r\n", 5);
    printf("mux %.6f s (%u scrolls)\n", elapsed(start),
           (unsigned)mux.windows[0].scroll_count);

    uint32_t sum = 0;
    start = clock();
    for (unsigned i = 0; i < 512; i++) {
        data[0] = (uint8_t)i;
        sum += ss_module_image_crc32(data, sizeof(data));
    }
    printf("crc %.6f s (sum %08x)\n", elapsed(start), (unsigned)sum);
    return 0;
}
