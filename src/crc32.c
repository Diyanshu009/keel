#include "internal.h"

/* CRC-32 (IEEE 802.3, reflected, polynomial 0xEDB88320). */
static uint32_t table[256];
static int ready;

static void init(void) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int j = 0; j < 8; j++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        table[i] = c;
    }
    ready = 1;
}

uint32_t keel_crc32(const void *data, size_t n) {
    if (!ready) init();
    const uint8_t *p = data;
    uint32_t c = 0xFFFFFFFFu;
    while (n--) c = table[(c ^ *p++) & 0xFF] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}
