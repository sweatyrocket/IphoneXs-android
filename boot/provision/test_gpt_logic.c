// Host test for gpt_logic.c.  usage: test-gpt-logic [IMAGE_OUT]
// With IMAGE_OUT, also writes a sparse 4 KiB-sector disk image with the
// primary and backup GPT for an independent check (sfdisk --sector-size 4096).
#include "gpt_logic.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;
#define CHECK(c, msg) do { if (!(c)) { printf("FAIL %s\n", msg); failures++; } } while (0)

static void guid_raw(const char *s, uint8_t out[16])
{
    uint8_t b[16];
    int n = 0;
    for (const char *p = s; *p && n < 16; p++) {
        if (*p == '-') continue;
        int hi = (*p >= 'A') ? (*p - 'A' + 10) : (*p - '0');
        p++;
        int lo = (*p >= 'A') ? (*p - 'A' + 10) : (*p - '0');
        b[n++] = (uint8_t)(hi << 4 | lo);
    }
    static const int order[16] = { 3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15 };
    for (int i = 0; i < 16; i++) out[i] = b[order[i]];
}

int main(int argc, char **argv)
{
    static uint8_t prim[GPT_PRIMARY_BYTES], back[GPT_BACKUP_BYTES];
    gpt_build(prim, back);
    const uint8_t *hdr = prim + GPT_LBS, *ent = prim + 2 * GPT_LBS;
    CHECK(gpt_classify(hdr, ent) == GPT_A3, "built table classifies as A3");
    CHECK(prim[510] == 0x55 && prim[511] == 0xaa && prim[446 + 4] == 0xee, "protective MBR");
    CHECK(!memcmp(back, ent, GPT_ENTRY_LBAS * GPT_LBS), "backup entries equal primary");
    const uint8_t *bh = back + GPT_ENTRY_LBAS * GPT_LBS;
    uint64_t v;
    memcpy(&v, bh + 24, 8); CHECK(v == GPT_DISK_LBAS - 1, "backup header my_lba");
    memcpy(&v, bh + 72, 8); CHECK(v == GPT_BACKUP_LBA, "backup entries lba");

    CHECK(A3_PARTS[0].first == A3_RUN_FIRST_LBA, "first partition starts the run range");
    CHECK(A3_PARTS[A3_NPARTS - 1].last + 1 == A3_RUN_END_LBA, "userdata ends the run range");
    for (int i = 0; i < A3_NPARTS; i++) {
        CHECK(A3_PARTS[i].first % 256 == 0 && (A3_PARTS[i].last + 1) % 256 == 0, "1 MiB aligned");
        CHECK(A3_PARTS[i].first >= GPT_FIRST_USABLE && A3_PARTS[i].last <= GPT_LAST_USABLE, "inside usable");
        if (i) CHECK(A3_PARTS[i].first == A3_PARTS[i - 1].last + 1, "contiguous, no overlap");
    }

    uint8_t bad[GPT_LBS];
    memcpy(bad, hdr, GPT_LBS);
    bad[100] ^= 1; /* outside the 92-byte CRC'd header: still valid */
    CHECK(gpt_classify(bad, ent) == GPT_A3, "bytes past header size ignored");
    memcpy(bad, hdr, GPT_LBS);
    bad[40] ^= 1;
    CHECK(gpt_classify(bad, ent) == GPT_UNKNOWN, "header CRC mismatch rejected");
    static uint8_t e2[GPT_ENTRY_LBAS * GPT_LBS];
    memcpy(e2, ent, sizeof(e2));
    e2[56] = 'X';
    CHECK(gpt_classify(hdr, e2) == GPT_UNKNOWN, "entries CRC mismatch rejected");

    /* Synthetic iOS table with the recorded phase-1 values. */
    static uint8_t ih[GPT_LBS], ie[GPT_ENTRY_LBAS * GPT_LBS];
    memcpy(ih, hdr, GPT_LBS);
    guid_raw("5028C76F-549C-4760-8850-7292E33EA982", ih + 56);
    guid_raw("7C3457EF-0000-11AA-AA11-00306543ECAC", ie);
    guid_raw("11111111-2222-3333-4444-555555555555", ie + 16);
    uint64_t f = GPT_FIRST_USABLE, l = GPT_LAST_USABLE;
    memcpy(ie + 32, &f, 8);
    memcpy(ie + 40, &l, 8);
    const char *nm = "Container";
    for (int k = 0; nm[k]; k++) ie[56 + 2 * k] = (uint8_t)nm[k];
    uint32_t c = gpt_crc32(ie, GPT_ENTRIES * GPT_ENTRY_SIZE);
    memcpy(ih + 88, &c, 4);
    memset(ih + 16, 0, 4);
    c = gpt_crc32(ih, 92);
    memcpy(ih + 16, &c, 4);
    CHECK(gpt_classify(ih, ie) == GPT_IOS, "recorded iOS layout classifies as iOS");
    l--;
    memcpy(ie + 40, &l, 8);
    c = gpt_crc32(ie, GPT_ENTRIES * GPT_ENTRY_SIZE);
    memcpy(ih + 88, &c, 4);
    memset(ih + 16, 0, 4);
    c = gpt_crc32(ih, 92);
    memcpy(ih + 16, &c, 4);
    CHECK(gpt_classify(ih, ie) == GPT_UNKNOWN, "different iOS extent rejected");

    if (argc > 1) {
        int fd = open(argv[1], O_RDWR | O_CREAT | O_TRUNC, 0644);
        if (fd < 0 || ftruncate(fd, (off_t)(GPT_DISK_LBAS * GPT_LBS)) < 0 ||
            pwrite(fd, prim, sizeof(prim), 0) != (ssize_t)sizeof(prim) ||
            pwrite(fd, back, sizeof(back), (off_t)(GPT_BACKUP_LBA * GPT_LBS)) != (ssize_t)sizeof(back)) {
            printf("FAIL image write\n");
            failures++;
        }
        if (fd >= 0) close(fd);
    }
    if (failures) {
        printf("GPT LOGIC TESTS FAILED: %d\n", failures);
        return 1;
    }
    printf("GPT LOGIC TESTS OK\n");
    return 0;
}
