#include "mux.h"

#include <stddef.h>

static void clear_row(uint8_t* row) {
    for (unsigned x = 0; x < SS_MUX_COLUMNS; x++) row[x] = ' ';
}

static void clear_screen(SSMuxWindow* window) {
    window->x = window->y = window->top = 0;
    for (unsigned y = 0; y < SS_MUX_ROWS_MAX; y++) clear_row(window->cells[y]);
}

int ss_mux_configure(SSMux* mux, uint8_t rows, uint8_t columns) {
    if (!mux || !rows || rows > SS_MUX_ROWS_MAX ||
        !columns || columns > SS_MUX_COLUMNS) return -1;
    mux->rows = rows;
    mux->columns = columns;
    mux->active = 0;
    for (unsigned n = 0; n < SS_MUX_WINDOWS; n++) {
        SSMuxWindow* window = &mux->windows[n];
        clear_screen(window);
        window->key_head = window->key_count = 0;
        window->scroll_count = 0;
    }
    return 0;
}

void ss_mux_init(SSMux* mux) {
    (void)ss_mux_configure(mux, SS_MUX_ROWS, SS_MUX_COLUMNS);
}

int ss_mux_set_rows(SSMux* mux, uint8_t rows) {
    return mux ? ss_mux_configure(mux, rows, mux->columns) : -1;
}

int ss_mux_set_columns(SSMux* mux, uint8_t columns) {
    return mux ? ss_mux_configure(mux, mux->rows, columns) : -1;
}

int ss_mux_region_decode(uint32_t start_offset, uint32_t d2, SSMuxRegion* out) {
    if (!out) return -1;
    uint32_t rows = (d2 & 0xffffu) + 1u;    /* d2.w = rows-1 */
    uint32_t columns = (d2 >> 16) + 1u;     /* d2.hw = columns-1 */
    /* Rows beyond the 31-row hardware text screen cannot be displayed; a
     * bogus report falls back to the known-good 25-row default. */
    if (!rows || rows > SS_MUX_ROWS_MAX) rows = SS_MUX_ROWS;
    if (!columns || columns > SS_MUX_COLUMNS) columns = SS_MUX_COLUMNS;
    out->rows = (uint8_t)rows;
    out->offset_supported = start_offset == 0;
    if (!out->offset_supported) columns = SS_MUX_COLUMNS;
    out->columns = (uint8_t)columns;
    return 0;
}

int ss_mux_select(SSMux* mux, uint8_t window) {
    if (!mux || window >= SS_MUX_WINDOWS) return -1;
    mux->active = window;
    return 0;
}

int ss_mux_clear(SSMux* mux, uint8_t window_id) {
    if (!mux || window_id >= SS_MUX_WINDOWS) return -1;
    clear_screen(&mux->windows[window_id]);
    return 0;
}

int ss_mux_locate(SSMux* mux, uint8_t window_id, uint8_t x, uint8_t y) {
    if (!mux || window_id >= SS_MUX_WINDOWS || x >= mux->columns ||
        y >= mux->rows)
        return -1;
    mux->windows[window_id].x = x;
    mux->windows[window_id].y = y;
    return 0;
}

static void newline(SSMuxWindow* window, uint8_t rows) {
    if (++window->y < rows) return;
    window->scroll_count++;
    window->top = (uint8_t)ss_mux_row_index(window, 1);
    window->y = rows - 1;
    clear_row(window->cells[ss_mux_row_index(window, window->y)]);
}

int ss_mux_write(SSMux* mux, uint8_t window_id, const uint8_t* data,
                 uint32_t size) {
    if (!mux || window_id >= SS_MUX_WINDOWS || (!data && size)) return -1;
    SSMuxWindow* window = &mux->windows[window_id];
    int wrapped = 0;
    for (uint32_t i = 0; i < size; i++) {
        uint8_t c = data[i];
        if (c == '\r') window->x = 0;
        else if (c == '\n') newline(window, mux->rows);
        else if (c == '\b') {
            if (window->x) window->x--;
            else if (window->y) {
                window->y--;
                window->x = mux->columns - 1u;
                wrapped = 1;
            }
        } else if (c >= 32 && c != 127) {
            unsigned row = ss_mux_row_index(window, window->y);
            window->cells[row][window->x++] = c;
            if (window->x == mux->columns) {
                window->x = 0;
                newline(window, mux->rows);
                wrapped = 1;
            }
        }
    }
    return wrapped;
}

int ss_mux_key_push(SSMux* mux, uint16_t key) {
    if (!mux || mux->active >= SS_MUX_WINDOWS) return -1;
    SSMuxWindow* window = &mux->windows[mux->active];
    if (window->key_count == SS_MUX_KEY_CAPACITY) return -1;
    unsigned tail = (window->key_head + window->key_count) % SS_MUX_KEY_CAPACITY;
    window->keys[tail] = key;
    window->key_count++;
    return 0;
}

int ss_mux_key_pop(SSMux* mux, uint8_t window_id) {
    if (!mux || window_id >= SS_MUX_WINDOWS) return -1;
    SSMuxWindow* window = &mux->windows[window_id];
    if (!window->key_count) return -1;
    int key = window->keys[window->key_head];
    window->key_head = (window->key_head + 1u) % SS_MUX_KEY_CAPACITY;
    window->key_count--;
    return key;
}

int ss_mux_key_event(SSMux* mux, uint16_t event) {
    if (!mux) return -1;
    uint8_t scan = (uint8_t)(event >> 8);
    if (scan >= 0x63 && scan <= 0x65) {
        uint8_t target = (uint8_t)(scan - 0x63);
        if (target == mux->active) return 0;
        mux->active = target;
        return 1;
    }
    if (!event) return 0;
    uint8_t ascii = (uint8_t)event;
    return ss_mux_key_push(mux, ascii ? ascii : event);
}
