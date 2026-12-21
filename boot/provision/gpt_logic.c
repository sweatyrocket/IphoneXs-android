// GPT for Android on the iPhone XS's NVMe namespace 1 (UEFI 2.x layout).
#include "gpt_logic.h"

#include <string.h>

const struct a3_part A3_PARTS[A3_NPARTS] = {
    { "system",     256,     262399 },   /* 1024 MiB */
    { "system_ext", 262400,  327935 },   /*  256 MiB */
    { "product",    327936,  917759 },   /* 2304 MiB */
    { "vendor",     917760,  1048831 },  /*  512 MiB */
    { "metadata",   1048832, 1052927 },  /*   16 MiB */
    { "userdata",   1052928, 15624959 }, /* the rest, 1 MiB aligned */
};

/* GUID text -> on-disk bytes (first three fields little-endian). */
static void guid(const char *s, uint8_t out[16])
{
    uint8_t b[16];
    int n = 0;
    for (const char *p = s; *p && n < 16; p++) {
        if (*p == '-')
            continue;
        int hi = (*p >= 'A') ? (*p - 'A' + 10) : (*p - '0');
        p++;
        int lo = (*p >= 'A') ? (*p - 'A' + 10) : (*p - '0');
        b[n++] = (uint8_t)(hi << 4 | lo);
    }
    static const int order[16] = { 3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15 };
    for (int i = 0; i < 16; i++)
        out[i] = b[order[i]];
}

static const char A3_DISK_GUID[] = "5A3D3210-0000-4000-8000-000000000321";
static const char LINUX_FS_TYPE[] = "0FC63DAF-8483-4772-8E79-3D69D8477DE4";
static const char IOS_DISK_GUID[] = "5028C76F-549C-4760-8850-7292E33EA982";
static const char APFS_TYPE[] = "7C3457EF-0000-11AA-AA11-00306543ECAC";

uint32_t gpt_crc32(const void *data, size_t len)
{
    const uint8_t *p = data;
    uint32_t c = 0xffffffffu;
    while (len--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
    }
    return ~c;
}

static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static uint32_t get32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t get64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

static void entries_build(uint8_t *e)
{
    memset(e, 0, GPT_ENTRY_LBAS * GPT_LBS);
    for (int i = 0; i < A3_NPARTS; i++) {
        uint8_t *p = e + (size_t)i * GPT_ENTRY_SIZE;
        char id[40] = "5A3D3210-0000-4000-8000-0000000003";
        static const char hex[] = "0123456789ABCDEF";
        id[34] = hex[((i + 1) >> 4) & 15];
        id[35] = hex[(i + 1) & 15];
        id[36] = 0;
        guid(LINUX_FS_TYPE, p);
        guid(id, p + 16);
        put64(p + 32, A3_PARTS[i].first);
        put64(p + 40, A3_PARTS[i].last);
        for (size_t k = 0; A3_PARTS[i].name[k] && k < 36; k++)
            p[56 + 2 * k] = (uint8_t)A3_PARTS[i].name[k];
    }
}

static void header_build(uint8_t *h, uint64_t my, uint64_t alt, uint64_t entries_lba,
                         uint32_t entries_crc)
{
    memset(h, 0, GPT_LBS);
    memcpy(h, "EFI PART", 8);
    put32(h + 8, 0x00010000);
    put32(h + 12, 92);
    put64(h + 24, my);
    put64(h + 32, alt);
    put64(h + 40, GPT_FIRST_USABLE);
    put64(h + 48, GPT_LAST_USABLE);
    guid(A3_DISK_GUID, h + 56);
    put64(h + 72, entries_lba);
    put32(h + 80, GPT_ENTRIES);
    put32(h + 84, GPT_ENTRY_SIZE);
    put32(h + 88, entries_crc);
    put32(h + 16, gpt_crc32(h, 92));
}

void gpt_build(uint8_t *primary, uint8_t *backup)
{
    memset(primary, 0, GPT_PRIMARY_BYTES);
    /* Protective MBR: one 0xEE partition over the disk (LBA count capped). */
    uint8_t *mbr = primary;
    uint8_t *pe = mbr + 446;
    pe[1] = 0x00; pe[2] = 0x02; pe[3] = 0x00;
    pe[4] = 0xee;
    pe[5] = 0xff; pe[6] = 0xff; pe[7] = 0xff;
    put32(pe + 8, 1);
    put32(pe + 12, GPT_DISK_LBAS - 1 > 0xffffffffull ? 0xffffffffu : (uint32_t)(GPT_DISK_LBAS - 1));
    mbr[510] = 0x55;
    mbr[511] = 0xaa;
    uint8_t *ent = primary + 2 * GPT_LBS;
    entries_build(ent);
    uint32_t ecrc = gpt_crc32(ent, GPT_ENTRIES * GPT_ENTRY_SIZE);
    header_build(primary + GPT_LBS, 1, GPT_DISK_LBAS - 1, 2, ecrc);
    memcpy(backup, ent, GPT_ENTRY_LBAS * GPT_LBS);
    header_build(backup + GPT_ENTRY_LBAS * GPT_LBS, GPT_DISK_LBAS - 1, 1, GPT_BACKUP_LBA, ecrc);
}

static int name_is(const uint8_t *e, const char *name)
{
    size_t n = strlen(name);
    for (size_t k = 0; k < 36; k++) {
        uint16_t c = (uint16_t)(e[56 + 2 * k] | e[57 + 2 * k] << 8);
        if (k < n ? c != (uint8_t)name[k] : c != 0)
            return 0;
    }
    return 1;
}

static int header_valid(const uint8_t *h)
{
    if (memcmp(h, "EFI PART", 8) || get32(h + 12) != 92 || get64(h + 24) != 1 ||
        get64(h + 32) != GPT_DISK_LBAS - 1 || get64(h + 40) != GPT_FIRST_USABLE ||
        get64(h + 48) != GPT_LAST_USABLE || get64(h + 72) != 2 ||
        get32(h + 80) != GPT_ENTRIES || get32(h + 84) != GPT_ENTRY_SIZE)
        return 0;
    uint8_t c[92];
    memcpy(c, h, 92);
    put32(c + 16, 0);
    return gpt_crc32(c, 92) == get32(h + 16);
}

enum gpt_kind gpt_classify(const uint8_t *hdr, const uint8_t *entries)
{
    if (!header_valid(hdr) ||
        gpt_crc32(entries, GPT_ENTRIES * GPT_ENTRY_SIZE) != get32(hdr + 88))
        return GPT_UNKNOWN;
    static const uint8_t zero[16];
    uint8_t g[16];
    int used = 0;
    for (unsigned i = 0; i < GPT_ENTRIES; i++)
        if (memcmp(entries + (size_t)i * GPT_ENTRY_SIZE, zero, 16))
            used++;

    guid(IOS_DISK_GUID, g);
    if (!memcmp(hdr + 56, g, 16) && used == 1) {
        const uint8_t *e = entries;
        guid(APFS_TYPE, g);
        if (!memcmp(e, g, 16) && get64(e + 32) == GPT_FIRST_USABLE &&
            get64(e + 40) == GPT_LAST_USABLE && name_is(e, "Container"))
            return GPT_IOS;
        return GPT_UNKNOWN;
    }
    guid(A3_DISK_GUID, g);
    if (!memcmp(hdr + 56, g, 16) && used == A3_NPARTS) {
        uint8_t want[GPT_ENTRY_LBAS * GPT_LBS];
        entries_build(want);
        return memcmp(want, entries, GPT_ENTRIES * GPT_ENTRY_SIZE) ? GPT_UNKNOWN : GPT_A3;
    }
    return GPT_UNKNOWN;
}
