#ifndef A3_GPT_LOGIC_H
#define A3_GPT_LOGIC_H

#include <stddef.h>
#include <stdint.h>

/* The iPhone XS NVMe namespace 1:
 * 4 KiB logical blocks, 15,625,000 of them; GPT with 128 entries of 128 B
 * (LBA 2-5), usable LBA 6-15624994. */
#define GPT_LBS 4096u
#define GPT_DISK_LBAS 15625000ull
#define GPT_ENTRIES 128u
#define GPT_ENTRY_SIZE 128u
#define GPT_ENTRY_LBAS 4u /* 128 * 128 B / 4096 */
#define GPT_FIRST_USABLE 6ull
#define GPT_LAST_USABLE (GPT_DISK_LBAS - 1 - GPT_ENTRY_LBAS - 1)
#define GPT_PRIMARY_BYTES ((2 + GPT_ENTRY_LBAS) * GPT_LBS)   /* LBA 0-5 */
#define GPT_BACKUP_BYTES ((GPT_ENTRY_LBAS + 1) * GPT_LBS)    /* last 5 LBAs */
#define GPT_BACKUP_LBA (GPT_DISK_LBAS - 1 - GPT_ENTRY_LBAS)  /* backup entries */

struct a3_part {
    const char *name;
    uint64_t first, last; /* inclusive LBAs */
};

#define A3_NPARTS 6
extern const struct a3_part A3_PARTS[A3_NPARTS];
/* The writable range the running system gets (DT apple,write-ranges). */
#define A3_RUN_FIRST_LBA 256ull
#define A3_RUN_END_LBA 15624960ull /* exclusive */

enum gpt_kind { GPT_UNKNOWN = 0, GPT_IOS = 1, GPT_A3 = 2 };

uint32_t gpt_crc32(const void *data, size_t len);
/* primary: GPT_PRIMARY_BYTES (protective MBR, header, entries);
 * backup: GPT_BACKUP_BYTES (entries, then header), for LBA GPT_BACKUP_LBA. */
void gpt_build(uint8_t *primary, uint8_t *backup);
/* hdr: one LBA (LBA 1), entries: GPT_ENTRY_LBAS LBAs. */
enum gpt_kind gpt_classify(const uint8_t *hdr, const uint8_t *entries);

#endif
