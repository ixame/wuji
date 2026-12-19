/*
 * Copyright (c) the ios-hyper authors (HakiOS loader). Portions adapted for wuji's boot menu.
 *
 * This file contains Original Code and/or Modifications of Original Code as defined in and that are subject to the Apple
 * Public Source License Version 2.0 (the 'License'). You may not use this file except in compliance with the License.
 * Please obtain a copy of the License at http://www.opensource.apple.com/apsl/ and read it before using this file.
 *
 * The Original Code and all software distributed under the License are distributed on an 'AS IS' basis, WITHOUT WARRANTY
 * OF ANY KIND, EITHER EXPRESS OR IMPLIED, AND APPLE HEREBY DISCLAIMS ALL SUCH WARRANTIES, INCLUDING WITHOUT LIMITATION, ANY
 * WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE, QUIET ENJOYMENT OR NON-INFRINGEMENT. Please see the
 * License for the specific language governing rights and limitations under the License.
 *
 * Source: ios-hyper arch/arm64/boot/src/slot.c (APSL-2.0, from HakiOS's xnuloader), slot_flags and slot_flags_one,
 * rewritten for EDK2 types. Included by menu.c; used only by an image installed on boot_b (menu_cfg.installed).
 *
 * Qualcomm's bootloader keeps a slot's state in the attributes of its GPT entries: bits 48-49 priority, 50 active, 51-53
 * retries left, 54 boot successful, 55 unbootable. Finding the active slot's boot_X unbootable, it makes the other slot
 * active by itself. The menu only changes the selected iPadOS slot's boot entry, in the primary GPT and in the
 * backup, each with its CRCs, and reads both back. Nothing else of the table is touched; an entry that already has the
 * bits is not written.
 */
#define SLOT_ACTIVE             (1ULL << 50)
#define SLOT_SUCCESSFUL         (1ULL << 54)
#define SLOT_UNBOOTABLE         (1ULL << 55)
#define SLOT_BUF                0x10000

static UINT8 slot_buf[SLOT_BUF] __attribute__((aligned(4096)));    /* one GPT: header block + up to 60 KB of table */

static UINT32 slot_crc32(const UINT8 *p, UINT64 n) {
    UINT32 c = 0xffffffffu;
    for (UINT64 i = 0; i < n; i++) {
        c ^= p[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1)));
    }
    return ~c;
}

static int slot_name_is(const UINT8 *e, const char *name) {
    unsigned k = 0;
    for (; k < 36 && name[k]; k++)
        if (e[56 + 2*k] != (UINT8)name[k] || e[57 + 2*k] != 0) return 0;
    return k < 36 && e[56 + 2*k] == 0 && e[57 + 2*k] == 0;
}

static void slot_copy(void *d, const void *s, UINTN n) { UINT8 *a = d; const UINT8 *b = s; while (n--) *a++ = *b++; }
static int slot_same(const void *x, const void *y, UINTN n) { const UINT8 *a = x, *b = y; while (n--) if (*a++ != *b++) return 0; return 1; }
static UINT32 rd32(const UINT8 *p) { UINT32 v; slot_copy(&v, p, 4); return v; }
static UINT64 rd64(const UINT8 *p) { UINT64 v; slot_copy(&v, p, 8); return v; }
static void wr32(UINT8 *p, UINT32 v) { slot_copy(p, &v, 4); }

/* One GPT of BIO, its header at block HLBA: NAME's attributes made (attr & ~clear) | set. 1 done or already so, 0 no such
 * entry here, -1 something wrong. Check both copies against the original entry CRC before committing. */
static int slot_flags_one(EFI_BLOCK_IO_PROTOCOL *bio, UINT64 hlba, const char *name, UINT64 set, UINT64 clear,
                          UINT32 *table_crc, int apply) {
    UINT32 bs = bio->Media->BlockSize, id = bio->Media->MediaId;
    UINT8 header[512], *ents = slot_buf + 0x1000;
    if (bs < 512 || bs > 0x1000 || EFI_ERROR(bio->ReadBlocks(bio, id, hlba, bs, slot_buf)) || !slot_same(slot_buf, "EFI PART", 8))
        return 0;
    slot_copy(header, slot_buf, sizeof(header));
    UINT32 hsize = rd32(header + 12), count = rd32(header + 80), esize = rd32(header + 84);
    UINT64 elba = rd64(header + 72), bytes = (UINT64)count * esize, len = (bytes + bs - 1) / bs * bs;
    UINT64 last = bio->Media->LastBlock;
    if (hsize < 92 || hsize > sizeof(header) || esize < 128 || !bytes || len > SLOT_BUF - 0x1000 ||
        rd64(header + 24) != hlba || rd64(header + 32) != (hlba == 1 ? last : 1) ||
        rd64(header + 40) > rd64(header + 48) || rd64(header + 48) >= last ||
        elba < 2 || elba >= last || len / bs > last - elba ||
        (hlba == 1 ? elba + len/bs > rd64(header + 40) : elba <= rd64(header + 48))) return -1;
    UINT8 h2[512];
    slot_copy(h2, header, sizeof(h2));
    wr32(h2 + 16, 0);
    if (slot_crc32(h2, hsize) != rd32(header + 16)) return -1;
    if (EFI_ERROR(bio->ReadBlocks(bio, id, elba, len, ents)) || slot_crc32(ents, bytes) != rd32(header + 88)) return -1;
    // Both GPT copies must agree before writing. Reject the wrong slot, an
    // unconfirmed fallback OS or a duplicate name. Never touch the Android entry.
    if (!apply && hlba == 1) *table_crc = rd32(header + 88);
    else if (*table_crc != rd32(header + 88)) return -1;
    unsigned targets = 0, peers = 0;
    const char *peer = name[5] == 'a' ? "boot_b" : "boot_a";
    for (UINT32 i = 0; i < count; ++i) {
        UINT8 *e = ents + (UINT64)i * esize;
        UINT64 flags = rd64(e + 48);
        if (slot_name_is(e, name)) {
            if ((flags & (SLOT_ACTIVE | SLOT_UNBOOTABLE)) != SLOT_ACTIVE) return -1;
            ++targets;
        }
        if (slot_name_is(e, peer)) {
            if ((flags & (SLOT_ACTIVE | SLOT_UNBOOTABLE | SLOT_SUCCESSFUL)) != SLOT_SUCCESSFUL) return -1;
            ++peers;
        }
    }
    if (!targets) return 0;
    if (targets != 1 || peers != 1) return -1;
    if (!apply) return 1;
    for (UINT32 i = 0; i < count; i++) {
        UINT8 *e = ents + (UINT64)i * esize;
        if (!slot_name_is(e, name)) continue;
        UINT64 attr = rd64(e + 48), now = (attr & ~clear) | set;
        if (now == attr) return 1;
        slot_copy(e + 48, &now, 8);
        wr32(header + 88, slot_crc32(ents, bytes));
        wr32(header + 16, 0);
        wr32(header + 16, slot_crc32(header, hsize));
        /* the table first, then the header that vouches for it */
        if (EFI_ERROR(bio->WriteBlocks(bio, id, elba, len, ents))) return -1;
        if (EFI_ERROR(bio->ReadBlocks(bio, id, hlba, bs, slot_buf))) return -1;
        slot_copy(slot_buf, header, hsize);
        if (EFI_ERROR(bio->WriteBlocks(bio, id, hlba, bs, slot_buf))) return -1;
        if (bio->FlushBlocks && EFI_ERROR(bio->FlushBlocks(bio))) return -1;
        if (EFI_ERROR(bio->ReadBlocks(bio, id, hlba, bs, slot_buf)) || !slot_same(slot_buf, header, hsize)) return -1;
        if (EFI_ERROR(bio->ReadBlocks(bio, id, elba, len, ents)) || !slot_same(ents + (UINT64)i * esize + 48, &now, 8) ||
            slot_crc32(ents, bytes) != rd32(header + 88))
            return -1;
        return 1;
    }
    return 0;
}

/* The raw unit whose GPT has NAME gets SET / CLEAR in both of its tables. 1 when both were done. */
static int slot_flags(EFI_BOOT_SERVICES *bs, const char *name, UINT64 set, UINT64 clear) {
    static EFI_GUID blk = EFI_BLOCK_IO_PROTOCOL_GUID;
    EFI_HANDLE *handles;
    UINTN count;
    int result = 0;
    if (EFI_ERROR(bs->LocateHandleBuffer(ByProtocol, &blk, NULL, &count, &handles))) return 0;
    for (UINTN i = 0; i < count && result == 0; i++) {
        EFI_BLOCK_IO_PROTOCOL *bio;
        UINT32 crc = 0;
        if (EFI_ERROR(bs->HandleProtocol(handles[i], &blk, (VOID **)&bio)) || !bio || !bio->Media ||
            bio->Media->LogicalPartition || bio->Media->ReadOnly || bio->Media->RemovableMedia ||
            !bio->Media->MediaPresent || bio->Media->BlockSize != 4096)
            continue;
        UINT64 backup = bio->Media->LastBlock;
        int p = slot_flags_one(bio, 1, name, set, clear, &crc, 0);
        if (p == 0) continue;                       /* not this unit */
        if (p < 0) { result = -1; break; }
        result = slot_flags_one(bio, backup, name, set, clear, &crc, 0) == 1 &&
                 slot_flags_one(bio, backup, name, set, clear, &crc, 1) == 1 &&
                 slot_flags_one(bio, 1, name, set, clear, &crc, 1) == 1 ? 1 : -1;
    }
    bs->FreePool(handles);
    return result > 0;
}
