/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/dev/slpi_oem130_trial.h.
 * Modified 2026-12-02 to 2026-12-18. See ../NOTICE.md and ../../adsp/LICENSE-APSL-2.0.txt. */
/* SPDX-License-Identifier: APSL-2.0
 * From instantnoodle-xnu, xnu/files/bsd/dev/slpi_oem130_ro.h.
 * Modified 2026-12-18. See ../NOTICE.md and ../../adsp/LICENSE-APSL-2.0.txt. */
/* Publish IN2010 board words in global SMEM item 130 before authentication.
 * The caller holds TCSR mutex 3 throughout, including rollback. The two
 * vectors with IDs 3 and 4 require blank source slots before publication. */
#include "slpi_oem130.h"

struct so130_word {
    unsigned offset;
    uint32_t value;
};

#include "slpi_oem130_words.h"
_Static_assert(SO130_NWORDS == sizeof(so130_oem_words) / sizeof(so130_oem_words[0]), "board word count");
_Static_assert(SO130_NWORDS <= 64, "ownership bitmap");

static int so130_entry(const struct slpi_report *r)
{
    return r->global_partitions == 1 && r->global130_count == 1 && r->global130.id == 130 &&
           r->global130.host0 == 0xfffe && r->global130.host1 == 0xfffe && r->global130.bytes == SO130_BYTES &&
           !(r->global130.offset & 3) && r->global130.offset >= 48 &&
           r->global130.offset <= SLPI_SMEM_TOC - SO130_BYTES;
}

static int so130_read_word(slpi_read_fn rd, void *ctx, uint32_t offset, uint32_t *word)
{
    uint8_t b[4];
    if (!slpi_read(rd, ctx, offset, b, 4))
        return 0;
    *word = slpi_u32(b);
    return 1;
}

static int so130_vector_id(unsigned off)
{
    return off == 4 + 3 * SO130_VECTOR_BYTES || off == 4 + 4 * SO130_VECTOR_BYTES;
}

/* Roll back a partial publication. Keep ownership on conflict so a
 * replacement written by another actor is never overwritten. */
static int so130_restore_locked(struct so130_state *t, const struct slpi_report *r, slpi_read_fn rd, so130_write_fn wr,
                                void *ctx)
{
    if (!t->owned)
        return 1;
    if (!so130_entry(r) || r->global130.offset != t->offset)
        return 0;
    for (unsigned i = 0; i < SO130_NWORDS; i++)
        if (t->owned & (1ull << i)) {
            uint32_t v;
            const struct so130_word *w = &so130_oem_words[i];
            if (!so130_read_word(rd, ctx, t->offset + w->offset, &v) || (v && v != w->value))
                return 0;
        }
    /* Withdraw the two vector IDs before retiring their payloads. */
    for (unsigned pass = 0; pass < 2; pass++)
        for (unsigned i = 0; i < SO130_NWORDS; i++) {
            const struct so130_word *w = &so130_oem_words[i];
            uint64_t bit = 1ull << i;
            uint32_t v;
            if (!(t->owned & bit) || so130_vector_id(w->offset) != (pass == 0))
                continue;
            if (!so130_read_word(rd, ctx, t->offset + w->offset, &v))
                return 0;
            if (v) {
                if (v != w->value)
                    return 0;
                wr(ctx, t->offset + w->offset, 0);
                if (!so130_read_word(rd, ctx, t->offset + w->offset, &v) || v)
                    return 0;
            }
            t->owned &= ~bit;
        }
    return !t->owned;
}

int so130_publish_locked(struct so130_state *t, const struct slpi_report *r, slpi_read_fn rd, so130_write_fn wr,
                         void *ctx)
{
    if (t->owned || !so130_entry(r))
        return 0;
    /* Changing a vector ID also makes slots 1/2 discoverable. Require both
  * complete physical vectors to be blank, including unmodified neighbors. */
    uint32_t base = r->global130.offset;
    for (unsigned p = 0; p < 2; p++)
        for (unsigned off = 4 + 3 * SO130_VECTOR_BYTES; off < 4 + 5 * SO130_VECTOR_BYTES; off += 4) {
            uint32_t v;
            if (!so130_read_word(rd, ctx, base + off, &v) || v)
                return 0;
        }
    t->offset = base;
    for (unsigned pass = 0; pass < 2; pass++)
        for (unsigned i = 0; i < SO130_NWORDS; i++) {
            const struct so130_word *w = &so130_oem_words[i];
            uint32_t v;
            if (so130_vector_id(w->offset) != (pass == 1))
                continue;
            if (!so130_read_word(rd, ctx, base + w->offset, &v) || v)
                goto rollback;
            t->owned |= 1ull << i;
            wr(ctx, base + w->offset, w->value);
            if (!so130_read_word(rd, ctx, base + w->offset, &v) || v != w->value)
                goto rollback;
        }
    return 1;
rollback:
    (void)so130_restore_locked(t, r, rd, wr, ctx);
    return 0;
}
