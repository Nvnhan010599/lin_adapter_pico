/* store.c - see store.h */
#include "store.h"
#include "sha256.h"

#include "hardware/flash.h"
#include "pico/flash.h"
#include "pico/stdlib.h"
#include <string.h>

/* the last sector but one: the last is written by a workaround of the boot loader (erratum RP2350-E10) */
#define AT      (PICO_FLASH_SIZE_BYTES - 2u * FLASH_SECTOR_SIZE)
#define MAGIC   0x314E494Cu              /* "LIN1": another layout of net_settings_t needs another number */

typedef struct {
    uint32_t       magic;
    net_settings_t set;
    uint8_t        check[SHA256_SIZE];
} record_t;

static union { record_t r; uint8_t page[FLASH_PAGE_SIZE]; } Page;
_Static_assert(sizeof(record_t) <= FLASH_PAGE_SIZE, "one page");

static void checksum(const record_t *r, uint8_t out[SHA256_SIZE])
{
    sha256_t s;
    sha256_start(&s);
    sha256_add(&s, r, offsetof(record_t, check));
    sha256_end(&s, out);
}

bool store_load(net_settings_t *s)
{
    const record_t *r = (const record_t *)(XIP_BASE + AT);
    uint8_t         want[SHA256_SIZE];
    checksum(r, want);
    if ((r->magic != MAGIC) || (memcmp(want, r->check, sizeof(want)) != 0)) {
        return false;
    }
    *s = r->set;
    return true;
}

static void write(void *unused)
{
    (void)unused;
    flash_range_erase(AT, FLASH_SECTOR_SIZE);
    flash_range_program(AT, Page.page, FLASH_PAGE_SIZE);
}

bool store_save(const net_settings_t *s)
{
    net_settings_t back;
    memset(&Page, 0, sizeof(Page));
    Page.r.magic = MAGIC;
    Page.r.set   = *s;
    checksum(&Page.r, Page.r.check);
    return (flash_safe_execute(write, NULL, 500u) == PICO_OK) && store_load(&back)
           && (memcmp(&Page.r, (const void *)(XIP_BASE + AT), sizeof(record_t)) == 0);
}
