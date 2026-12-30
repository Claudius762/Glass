/* SPDX-License-Identifier: MIT */
/* Host tests for AppleAopHandoverCore: a new driver goes on with a running AOP (H3, H5..H10). */

#include <stdio.h>
#include <string.h>

#include "../AppleAopAfkCore.h"
#include "../AppleAopHandoverCore.h"

static int failures;

#define check(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                       \
            failures++;                                                                  \
        }                                                                                \
    } while (0)

#define PAGE 0x4000u

static const struct ntasi_aop_handover_place place = {
    0x10002000000ull, 0x1000000ull, 0x2000000ull, 0x8000000ull, 0x100000u, 0x100000u, 0x300000u,
};

/* A session: two endpoints with rings, the audio service on 0x22, one sensor service. */
static struct ntasi_aop_handover_record session(void)
{
    struct ntasi_aop_handover_record r;
    unsigned i;

    memset(&r, 0, sizeof(r));
    r.arena_phys = place.arena_phys;
    r.arena_size = place.arena_size;
    r.dva_sid0 = place.dva_sid0;
    r.dva_sid1 = place.dva_sid1;
    r.setup_cursor = 5u * PAGE;
    r.rtkit_cursor = 16u * PAGE;
    r.stopped = (1u << 2) | (1u << 4);
    r.app_ep_mask = r.stopped;
    r.audio_ep = 0x22u;
    r.audio_channel = 7u;
    r.epic_sub_version = 4u;
    r.service_count = 1u;
    r.services[0].ep = 0x24u;
    r.services[0].chan = 1u;
    memcpy(r.services[0].name, "als", 4);
    for (i = 2u; i <= 4u; i += 2u) {
        struct ntasi_aop_handover_slot *s = &r.slots[i];

        s->started = 1u;
        s->state = (uint32_t)NTASI_AOP_EP_RUNNING;
        s->arena_offset = place.rtkit_offset + i * PAGE;
        s->length = PAGE;
        s->rx.block_size = 0x40u;
        s->rx.buf_size = 0x1000u;
        s->tx.offset = 0x2000u;
        s->tx.block_size = 0x40u;
        s->tx.buf_size = 0x1000u;
    }
    ntasi_aop_handover_seal(&r);
    return r;
}

static enum ntasi_aop_handover_result plan(bool run, const struct ntasi_aop_handover_record *r)
{
    return ntasi_aop_handover_plan(run, r, sizeof(*r), &place);
}

static void test_plan(void)
{
    struct ntasi_aop_handover_record r = session();

    check(plan(true, &r) == NTASI_AOP_HANDOVER_TAKE);
    /* H3, H6: a halted AOP is started, whatever the record says. */
    check(plan(false, &r) == NTASI_AOP_HANDOVER_BOOT);
    check(ntasi_aop_handover_plan(false, NULL, 0u, &place) == NTASI_AOP_HANDOVER_BOOT);
    /* H5 */
    check(ntasi_aop_handover_plan(true, NULL, 0u, &place) == NTASI_AOP_HANDOVER_NO_RECORD);
}

/* H7 */
static void test_damage(void)
{
    struct ntasi_aop_handover_record r = session();
    unsigned char *b = (unsigned char *)&r;
    size_t i;
    int taken = 0;

    for (i = 0u; i < sizeof(r); i++) {
        b[i] ^= 0x10u;
        if (plan(true, &r) != NTASI_AOP_HANDOVER_BAD_RECORD)
            taken++;
        b[i] ^= 0x10u;
    }
    check(taken == 0);
    check(plan(true, &r) == NTASI_AOP_HANDOVER_TAKE);
    for (i = 0u; i < sizeof(r); i += 13u)
        check(ntasi_aop_handover_plan(true, &r, i, &place) == NTASI_AOP_HANDOVER_BAD_RECORD);
    check(ntasi_aop_handover_plan(true, &r, sizeof(r) + 4u, &place) ==
          NTASI_AOP_HANDOVER_BAD_RECORD);
}

/* Changes one thing, seals the record again (so the CRC is right) and wants it refused. */
#define refused(change)                                                                  \
    do {                                                                                 \
        struct ntasi_aop_handover_record r = session();                                  \
        change;                                                                          \
        ntasi_aop_handover_seal(&r);                                                     \
        check(plan(true, &r) == NTASI_AOP_HANDOVER_BAD_RECORD);                             \
    } while (0)

#define accepted(change)                                                                 \
    do {                                                                                 \
        struct ntasi_aop_handover_record r = session();                                  \
        change;                                                                          \
        ntasi_aop_handover_seal(&r);                                                     \
        check(plan(true, &r) == NTASI_AOP_HANDOVER_TAKE);                                \
    } while (0)

/* H6 */
static void test_session(void)
{
    refused(r.arena_phys += PAGE);
    refused(r.arena_size -= PAGE);
    refused(r.dva_sid0 ^= PAGE);
    refused(r.dva_sid1 ^= PAGE);
}

/* H8 */
static void test_bounds(void)
{
    refused(r.setup_cursor = place.setup_capacity + PAGE);
    refused(r.rtkit_cursor = place.rtkit_capacity + PAGE);
    refused(r.setup_cursor = 5u);
    refused(r.rtkit_cursor += 4u);
    accepted(r.rtkit_cursor = place.rtkit_capacity);

    /* the buffer: below the RTKit part, past the cursor, not on a page, a wrap */
    refused(r.slots[2].arena_offset = place.rtkit_offset - PAGE);
    refused(r.slots[2].arena_offset = place.rtkit_offset + r.rtkit_cursor);
    refused(r.slots[2].arena_offset += 0x40u);
    refused(r.slots[2].length = r.rtkit_cursor);
    refused(r.slots[2].length = 0xfffffff0u);
    refused(r.slots[2].arena_offset = 0xffffc000u);
    /* two endpoints in one buffer */
    refused(r.slots[4].arena_offset = r.slots[2].arena_offset);

    /* the rings: three header blocks and the data have to fit the buffer */
    refused(r.slots[2].rx.offset = PAGE);
    refused(r.slots[2].rx.offset = 0xfffffff0u);
    refused(r.slots[2].rx.offset += 1u); /* an unaligned pointer word faults */
    refused(r.slots[2].tx.offset += 4u);
    refused(r.slots[2].tx.buf_size = 0x2000u);
    refused(r.slots[2].tx.buf_size = 0xffffffc0u);
    refused(r.slots[2].tx.block_size = 0u);
    refused(r.slots[2].tx.block_size = 2u);
    refused(r.slots[2].tx.block_size = 0x60000000u);
    refused((r.slots[2].tx.block_size = 0x30u, r.slots[2].tx.buf_size = 0x300u));
    refused((r.slots[2].tx.block_size = 0x10u, r.slots[2].tx.buf_size = 0x10u));
    refused(r.slots[2].tx.buf_size = 0x1001u);
    refused(r.slots[2].rx.buf_size = 0u); /* a running endpoint has both rings */

    refused(r.slots[2].started = 2u);
    refused(r.slots[2].state = 99u);
    refused(r.slots[2].seq = 0x10000u);

    refused(r.audio_ep = 0x1fu);
    refused(r.audio_ep = 0x31u);
    refused(r.audio_ep = 0x23u); /* never started */
    refused(r.audio_seq = 0x10000u);
    refused(r.epic_sub_version = 0u);
    refused(r.epic_sub_version = 3u);
    accepted(r.epic_sub_version = 2u);
    refused(r.service_count = NTASI_AOP_HANDOVER_SERVICES + 1u);
    refused(r.services[0].ep = 0x1fu);
    refused(r.services[0].ep = 0x31u);
    refused(memset(r.services[0].name, 'x', sizeof(r.services[0].name)));
    refused(r.setup_done = 2u);
    refused(r.devices[1].attached = 2u);
    refused(r.devices[1].mute_supported = 2u);
}

/* What is woken is what was stopped: exactly the started endpoints. */
static void test_stopped(void)
{
    refused(r.stopped = 0u);
    refused(r.stopped = 1u << 2);
    refused(r.stopped |= 1u << 3);
    refused(r.stopped |= 1u << 17);
    /* an endpoint the firmware never finished setting up has no buffer yet */
    accepted((r.slots[6].started = 1u, r.slots[6].state = (uint32_t)NTASI_AOP_EP_INIT_SENT,
              r.stopped |= 1u << 6));
    refused((r.slots[6].started = 1u, r.slots[6].state = (uint32_t)NTASI_AOP_EP_RUNNING,
             r.stopped |= 1u << 6));
    /* nothing may hide in a slot that was not started */
    refused(r.slots[6].length = PAGE);
}

int main(void)
{
    test_plan();
    test_damage();
    test_session();
    test_bounds();
    test_stopped();
    if (failures != 0) {
        printf("AppleAopHandoverCore: %d FAILED\n", failures);
        return 1;
    }
    printf("AppleAopHandoverCore: all tests passed\n");
    return 0;
}
