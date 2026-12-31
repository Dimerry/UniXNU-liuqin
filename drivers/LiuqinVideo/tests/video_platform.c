/* SPDX-License-Identifier: GPL-2.0-only */
/* The SM8475 video clock controller sequences against a register model: PLLs lock only after RUN, RCG updates and root enables
 * complete, branches report CLK_OFF from their enable bit, GDSCs report power-up and power-down in their CFG register. */
#include "LiuqinVideoCc.h"
#include "LiuqinVideoSmmu.h"
#include "LiuqinVideoSecure.h"
#include <errno.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

struct model {
    uint32_t gcc[0x50000 / 4], cc[0x10000 / 4];
    unsigned delays, writes, core_resets;
    int stuck_pll;          /* PLL0 never locks */
    uint32_t order[64];     /* videocc offsets written to an enable bit, in order */
    unsigned ordered;
};
static uint32_t *reg(struct model *m, enum liuqin_video_cc_window w, uint32_t offset)
{
    if (w == LiuqinVideoGcc) {assert(offset >= 0x40000 && offset < 0x50000); return &m->gcc[offset / 4];}
    assert(offset < sizeof m->cc);
    return &m->cc[offset / 4];
}
static uint32_t rd(void *p, enum liuqin_video_cc_window w, uint32_t offset)
{
    struct model *m = p;
    uint32_t *r = reg(m, w, offset);
    if (w == LiuqinVideoCc) {
        /* PLL MODE: lock detect after RUN */
        if ((offset == 0x0000 || offset == 0x1000) && !(m->stuck_pll && offset == 0)) {
            if (m->cc[(offset + 4) / 4] & 1) *r |= 1u << 31; else *r &= ~(1u << 31);
        }
        /* RCG CMD: update completes, root follows ROOT_EN */
        if (offset == 0x8000) {
            *r &= ~1u;
            if (*r & 2) *r &= ~(1u << 31); else *r |= 1u << 31;
        }
        /* GDSC CFG: power state follows SW_COLLAPSE */
        if (offset == 0x804c + 4 || offset == 0x809c + 4) {
            const uint32_t gdscr = m->cc[(offset - 4) / 4];
            *r = (gdscr & 1) ? (1u << 15) : (1u << 16);
        }
    }
    /* branches: CLK_OFF follows the enable bit */
    if ((w == LiuqinVideoCc && (offset == 0x8064 || offset == 0x80b0)) || (w == LiuqinVideoGcc && offset == 0x42018)) {
        if (*r & 1) *r &= ~(1u << 31); else *r |= 1u << 31;
    }
    return *r;
}
static void wr(void *p, enum liuqin_video_cc_window w, uint32_t offset, uint32_t value)
{
    struct model *m = p;
    uint32_t *r = reg(m, w, offset);
    if (w == LiuqinVideoCc && (offset == 0x8064 || offset == 0x80b0 || offset == 0x804c || offset == 0x809c) && m->ordered < 64)
        m->order[m->ordered++] = offset | (value & 1) << 31;
    if (w == LiuqinVideoCc && offset == 0x8048 && (*r & 1) && !(value & 1)) m->core_resets++;
    /* Registers of the SM8550's controller that are others here: nothing may write them. */
    assert(w != LiuqinVideoCc || (offset != 0x80a4 && offset != 0x8070 && offset != 0x80c4 && offset != 0x80f4 && offset != 0x8124 && offset != 0x8140));
    *r = value;
    m->writes++;
}
static void delay(void *p, unsigned us) {struct model *m = p; m->delays += us;}

static void check_power_on(void)
{
    static struct model m;
    memset(&m, 0, sizeof m);
    m.cc[0x804c / 4] = 1;   /* both domains collapsed at reset */
    m.cc[0x809c / 4] = 1;
    m.cc[0x80b8 / 4] = 2;   /* hardware dividers: /3 and /2 */
    m.cc[0x806c / 4] = 1;
    struct liuqin_video_cc_io io = {&m, rd, wr, delay};
    struct liuqin_video_cc_state s = {0};
    assert(!liuqin_video_cc_configure(&io, &s, 1000000000u));   /* not a table rate */
    assert(!liuqin_video_cc_configure(&io, &s, 1600000000u));   /* the SM8550's fastest, not this chip's */
    assert(liuqin_video_cc_configure(&io, &s, 1332000000u));
    /* PLL0: L 69 with both calibration fields, alpha 0.375 in 16 bits; PLL1 at 1050 MHz as mainline's config */
    assert(m.cc[0x0010 / 4] == (0x45u | 0x44u << 16 | 0x44u << 24));
    assert(m.cc[0x0014 / 4] == 0x6000);
    assert(m.cc[0x1010 / 4] == (0x36u | 0x44u << 16 | 0x44u << 24) && m.cc[0x1014 / 4] == 0xb000);
    assert(m.cc[0x0020 / 4] == 0x20485699 && m.cc[0x0038 / 4] == 0x34 && m.cc[0x001c / 4] == 5);
    assert((m.cc[0x0000 / 4] & 5) == 4 && m.cc[0x0004 / 4] == 0);   /* reset released, output off, standby */
    assert((m.gcc[0x42004 / 4] & 1) && (m.gcc[0x42028 / 4] & 1));
    assert((m.cc[0x80e4 / 4] & 1) && (m.cc[0x8114 / 4] & 1) && (m.cc[0x8130 / 4] & 1));
    assert((m.cc[0x804c / 4] & 0xfff006) == (2u << 20 | 2u << 16 | 6u << 12));
    assert(s.mvs0_div == 3 && s.mvs0c_div == 2);

    assert(!liuqin_video_cc_hardware_on(&io, &s));   /* the controller first */
    m.ordered = 0;
    assert(liuqin_video_cc_controller_on(&io, &s));
    assert((m.cc[0x0000 / 4] & 1) && m.cc[0x0004 / 4] == 1 && (m.cc[0x0018 / 4] & 7) == 7);
    assert((m.cc[0x8004 / 4] & 0x71f) == (1u << 8 | 1u));    /* PLL0, pre-divider 1 */
    assert(!(m.cc[0x8000 / 4] & 2));                          /* force enable released */
    assert((m.gcc[0x42018 / 4] & 5) == 1);                    /* AXI on, reset released */
    assert(m.core_resets == 1 && !(m.cc[0x8048 / 4] & 1));    /* and the core's own reset */
    assert(liuqin_video_cc_hardware_on(&io, &s));
    /* MVS0C domain powered (collapse cleared, then retention), then its clock */
    assert(m.order[0] == 0x804cu && m.order[1] == 0x804cu && m.order[2] == (0x8064u | 1u << 31));
    assert(liuqin_video_cc_hardware_mode(&io, &s, true) && (m.cc[0x809c / 4] & 2));
    liuqin_video_cc_controller_off(&io, &s);
    assert(s.controller_on);                                   /* the core stays on while the hardware is */
    liuqin_video_cc_hardware_off(&io, &s);
    assert(!(m.cc[0x809c / 4] & 2) && (m.cc[0x809c / 4] & 1) && !s.hardware_on);
    liuqin_video_cc_controller_off(&io, &s);
    assert(!s.controller_on && (m.cc[0x804c / 4] & 1) && !(m.cc[0x0000 / 4] & 1) && (m.cc[0x8004 / 4] & 0x71f) == 0);
    printf("video clocks: configure, controller and core on, hardware mode, off: ok (%u writes, %u us)\n", m.writes, m.delays);
}

static void check_pll_timeout(void)
{
    static struct model m;
    memset(&m, 0, sizeof m);
    m.stuck_pll = 1;
    m.cc[0x804c / 4] = 1;
    struct liuqin_video_cc_io io = {&m, rd, wr, delay};
    struct liuqin_video_cc_state s = {0};
    assert(liuqin_video_cc_configure(&io, &s, 1332000000u));
    assert(!liuqin_video_cc_controller_on(&io, &s));
    assert(s.failed_step == LiuqinVideoStepPll0Lock && !s.controller_on);
    printf("video clocks: a PLL that never locks fails the controller: ok\n");
}

/* The apps SMMU domain: a bank no stream uses and the firmware left unconfigured, an ASID no enabled bank holds, one free slot per
 * SID; a SID already routed is refused; route and unroute. */
static uint32_t smmu[0xd0000 / 4];
static uint32_t srd(void *c, uint32_t o) {(void)c; assert(o < sizeof smmu); return smmu[o / 4];}
static void swr(void *c, uint32_t o, uint32_t v) {(void)c; assert(o < sizeof smmu); smmu[o / 4] = v;}
static void check_smmu(void)
{
    memset(smmu, 0, sizeof smmu);
    smmu[0] = 1u << 10;                                   /* sCR0: enabled, unmatched streams fault */
    smmu[0x20 / 4] = (1u << 30) | (1u << 27) | 16;      /* 16 stream-match groups */
    smmu[0x24 / 4] = (3u << 28) | 8;                     /* 16 register pages, 8 banks */
    smmu[0x28 / 4] = 1u << 12;
    const unsigned pages = 16;
    smmu[0x800 / 4] = 0x80000040u; smmu[0xc00 / 4] = 1;  /* USB's stream on bank 1 */
    smmu[0x804 / 4] = 0x80000100u; smmu[0xc04 / 4] = 7;  /* a bypass stream on the last bank */
    smmu[0x1000 / 4 + 2] = 0x1f300;                      /* bank 2 configured by firmware */
    smmu[(pages + 3) * 1024] = 1;                        /* bank 3 enabled */
    smmu[(pages + 3) * 1024 + 0x24 / 4] = 1u << 16;      /* holding ASID 1 */
    struct liuqin_video_smmu_io io = {NULL, srd, swr};
    struct liuqin_video_smmu_domain d;
    const uint16_t sids[2] = {0x2180, 0x2187};
    assert(!liuqin_video_smmu_pick(&io, sids, 2, 0x400, &d));
    assert(d.bank == 4 && d.asid == 2 && d.slots[0] == 2 && d.slots[1] == 3 && d.count == 2 && d.pages == pages);
    assert(!liuqin_video_smmu_route(&io, &d) && d.routed);
    assert(smmu[0xc08 / 4] == 4 && smmu[0x808 / 4] == 0x84002180u && smmu[0xc0c / 4] == 4 && smmu[0x80c / 4] == 0x84002187u);
    struct liuqin_video_smmu_domain again;
    assert(liuqin_video_smmu_pick(&io, sids, 2, 0x400, &again) == -EBUSY);
    /* the encoder's own stream goes to another bank with another ASID, beside the first domain */
    const uint16_t secure = LIUQIN_VIDEO_SECURE_SID;
    assert(!liuqin_video_smmu_pick(&io, &secure, 1, 0x400, &again) && again.bank == 5 && again.slots[0] == 4);
    smmu[(pages + 4) * 1024] = 1; smmu[(pages + 4) * 1024 + 0x24 / 4] = 2u << 16;
    assert(!liuqin_video_smmu_pick(&io, &secure, 1, 0x400, &again) && again.asid == 3);
    assert(!liuqin_video_smmu_route(&io, &again) && smmu[0x810 / 4] == 0x84002184u && smmu[0xc10 / 4] == 5);
    liuqin_video_smmu_unroute(&io, &again);
    smmu[(pages + 4) * 1024] = 0; smmu[(pages + 4) * 1024 + 0x24 / 4] = 0;
    liuqin_video_smmu_unroute(&io, &d);
    assert(smmu[0x808 / 4] == 0 && smmu[0xc08 / 4] == (2u << 16) && !d.routed);
    /* a stream in use that only the mask makes the same is refused too */
    smmu[0x808 / 4] = 0x80002580u; smmu[0xc08 / 4] = 5;
    assert(liuqin_video_smmu_pick(&io, sids, 2, 0x400, &again) == -EBUSY);
    smmu[0x808 / 4] = 0;
    /* banks that do stage 2 only are passed by */
    smmu[0x24 / 4] |= 5u << 16;
    assert(!liuqin_video_smmu_pick(&io, sids, 2, 0x400, &again) && again.bank == 5);
    /* every bank set up before, off now: the first one that no stream uses */
    for (unsigned i = 0; i < 8; ++i) smmu[0x1000 / 4 + i] = 0x10000;
    assert(!liuqin_video_smmu_pick(&io, sids, 2, 0x400, &again) && again.bank == 5);
    smmu[(pages + 5) * 1024] = 1;
    assert(!liuqin_video_smmu_pick(&io, sids, 2, 0x400, &again) && again.bank == 6);
    smmu[0] = 1;   /* the SMMU in client bypass: not driven */
    assert(liuqin_video_smmu_pick(&io, sids, 2, 0x400, &again) == -ENOTSUP);
    printf("apps SMMU: bank, ASID and slots picked, routed with the mask, refused when taken, unrouted: ok\n");
}

/* The secure world's assign call, byte for byte as Linux's qcom_scm_assign_mem gives it, and the region's pieces. */
static uint64_t u64(const uint8_t *p) {uint64_t v; memcpy(&v, p, 8); return v;}
static uint32_t u32(const uint8_t *p) {uint32_t v; memcpy(&v, p, 4); return v;}
static void check_secure(void)
{
    uint8_t page[LIUQIN_VIDEO_ASSIGN_BYTES + 8];
    memset(page, 0xa5, sizeof page);
    struct liuqin_video_assign call;
    const struct liuqin_video_owner to[2] = {{LiuqinVmHlos, 6}, {LiuqinVmNonPixel, 4}};
    assert(liuqin_video_assign_fill(page, 0x90000000, 0x8a0001000, 0x1000, to, 2, &call));
    assert(call.a == 0x90000040 && call.b == 16 && call.c == 0x90000000 && call.more == 0x900000c0);
    assert(u32(page) == 3 && u64(page + 64) == 0x8a0001000 && u64(page + 72) == 0x1000);
    assert(u32(page + 128) == 3 && u32(page + 132) == 6 && u64(page + 136) == 0 && u64(page + 144) == 0);
    assert(u32(page + 152) == 11 && u32(page + 156) == 4 && u64(page + 160) == 0 && u64(page + 168) == 0);
    assert(u64(page + 192) == 4 && u64(page + 200) == 0x90000080 && u64(page + 208) == 48 && u64(page + 216) == 0);
    assert(page[LIUQIN_VIDEO_ASSIGN_BYTES] == 0xa5);
    assert(!liuqin_video_assign_fill(page, 0x90000010, 0x1000, 0x1000, to, 1, &call) && !liuqin_video_assign_fill(page, 0x90000000, 0x1800, 0x1000, to, 1, &call));
    /* 7 arguments, the first, third and fifth of them pointers it reads */
    assert(LIUQIN_SCM_ASSIGN_ARGINFO == (7u | 1u << 4 | 1u << 8 | 1u << 12));
    uint32_t taken = 0, first = liuqin_video_secure_take(&taken, 204800);
    assert(first == 0x25700000);
    for (unsigned i = 1; i < LIUQIN_VIDEO_SECURE_PIECES; ++i) assert(liuqin_video_secure_take(&taken, 204800) == first + i * LIUQIN_VIDEO_SECURE_PIECE);
    assert(!liuqin_video_secure_take(&taken, 204800));
    assert(liuqin_video_secure_give(&taken, first + LIUQIN_VIDEO_SECURE_PIECE) && !liuqin_video_secure_give(&taken, first + LIUQIN_VIDEO_SECURE_PIECE));
    assert(liuqin_video_secure_take(&taken, 1) == first + LIUQIN_VIDEO_SECURE_PIECE);
    assert(!liuqin_video_secure_give(&taken, 0x25800000) && !liuqin_video_secure_give(&taken, first + 4096) && !liuqin_video_secure_give(&taken, 0));
    taken = 0;
    assert(!liuqin_video_secure_take(&taken, LIUQIN_VIDEO_SECURE_PIECE + 1) && !taken);
    printf("secure memory: the assign call and the region's pieces: ok\n");
}

int main(void)
{
    check_power_on();
    check_pll_timeout();
    check_smmu();
    check_secure();
    return 0;
}
