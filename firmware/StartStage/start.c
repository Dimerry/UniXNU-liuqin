// SPDX-License-Identifier: BSD-2-Clause-Patent
// The start stage: the menu, then macOS, Android or the installer. It runs before the firmware, in the state the bootloader leaves, so
// that Android's kernel finds everything it expects where the bootloader put it.
//   macOS    BootShim with the firmware behind it, entered where it lies
//   Android  its own kernel, entered with the bootloader's device tree (moved to a 2 MiB boundary first if it is not on one)
//   setup    the installer's kernel unpacked to LINUX_BASE, with its own device tree: the memory is the one the bootloader found
// macOS can ask for one of them ahead of its restart (package/NextStart.h): then there is no menu, once.
// The translation is on while it runs, for the caches; it covers only what the stage touches, so that no line of anybody else's memory
// is in the caches when it leaves.
#include <stdint.h>
#include <stddef.h>
#include "../../package/BootResetCore.h"
#include "../../package/NextStart.h"
#include "StartTable.h"
#include "StartMenu.h"
#include "StartTouch.h"
#include "Inflate.h"

#ifndef SPMI_CORE   // the arbiter's windows, sm8450.dtsi spmi@c400000; scripts/check-start-stage.py puts a model of it into memory
#define SPMI_CORE 0x0c400000ull
#define SPMI_CNFG 0x0c42d000ull
#define SPMI_OBSRVR 0x0c440000ull
#define SPMI_CHNLS 0x0c500000ull
#define SPMI_DEVICE 1
#endif
#ifndef TLMM_BASE   // the pins: sm8450.dtsi pinctrl@f100000, 4 KiB each
#define TLMM_BASE 0x0f100000ull
#endif
#define PANEL_BASE 0xb8000000ull
#define PANEL_BYTES 0x01400000ull                 // 1800 x 2880 pixels, up to a 2 MiB boundary
#define LINUX_BASE 0xc0000000ull                  // free in the bootloader's memory map and in the installer's device tree
#define LINUX_TOP 0xd0000000ull
#define MIB2 0x200000ull

enum {PON = 0x013, VOLUME_UP_GPIO = 0x18d, RT_STS = 0x10, POWER_BIT = 0x80, DOWN_BIT = 0x40};
enum {TOUCH_MISO = 16, TOUCH_MOSI, TOUCH_CLK, TOUCH_CS};   // qup4's, sm8475-xiaomi-liuqin.dts spi4
enum {DEVICE, WRITE_BACK, WRITE_COMBINE};         // MAIR_EL1's entries

extern char _head[], stage_end[];
extern struct start_table start_table;
extern const uint8_t touch_firmware[], touch_firmware_end[];   // head.S
void mmu_off(void);
void *memcpy(void *to, const void *from, size_t n) {char *t = to; const char *f = from; while (n--) *t++ = *f++; return to;}
void *memset(void *to, int c, size_t n) {char *t = to; while (n--) *t++ = (char)c; return to;}
int memcmp(const void *a, const void *b, size_t n) {
  const uint8_t *p = a, *q = b;
  for (; n; --n, ++p, ++q) if (*p != *q) return *p - *q;
  return 0;
}

// ---- translation: 39 bits of addresses, 2 MiB blocks, only for what was asked for
static uint64_t level1[512] __attribute__((aligned(4096))), level2[4][512] __attribute__((aligned(4096)));
static void map(uint64_t at, uint64_t bytes, unsigned kind) {
  for (uint64_t end = at + bytes, block = at & ~(MIB2 - 1); block < end; block += MIB2) {
    const unsigned i = (unsigned)(block >> 30) & 511;
    if (i > 3) return;   // what the stage touches lies below 4 GiB
    level1[i] = (uint64_t)(uintptr_t)level2[i] | 3;
    // valid block, access flag, inner shareable; only the stage itself is run from
    level2[i][block >> 21 & 511] = block | 1 | kind << 2 | 3 << 8 | 1 << 10 | (kind == WRITE_BACK ? 0 : 3ull << 53);
  }
  __asm__ volatile("dsb ishst\n\tisb");
}
static void mmu_on(void) {
  uint64_t range, control;
  __asm__("mrs %0, id_aa64mmfr0_el1" : "=r"(range));
  range &= 7;
  const uint64_t tcr = 25 | 1 << 8 | 1 << 10 | 3 << 12 | 1 << 23 | range << 32;   // 39 bits, cached walks, 4 KiB, no upper half
  __asm__ volatile("msr mair_el1, %0\n\tmsr tcr_el1, %1\n\tmsr ttbr0_el1, %2\n\tisb\n\ttlbi vmalle1\n\tdsb sy\n\tisb"
                   :: "r"(0x44ff00ull), "r"(tcr), "r"(level1));   // 0 Device-nGnRnE, 1 write back, 2 not cached
  __asm__ volatile("mrs %0, sctlr_el1" : "=r"(control));
  __asm__ volatile("msr sctlr_el1, %0\n\tisb" :: "r"((control & ~(1ull << 19)) | 0x1005));   // M, C, I; memory may be both written and run
}
static void clean(uint64_t at, uint64_t bytes) {   // to memory, and out of the caches
  uint64_t line;
  __asm__("mrs %0, ctr_el0" : "=r"(line));
  line = 4ull << (line >> 16 & 15);
  for (uint64_t p = at & ~(line - 1); p < at + bytes; p += line) __asm__ volatile("dc civac, %0" :: "r"(p));
  __asm__ volatile("dsb sy");
}

// ---- time and keys
static uint64_t ticks(void) {uint64_t t; __asm__ volatile("isb\n\tmrs %0, cntvct_el0" : "=r"(t)); return t;}
static const struct br_arbiter arbiter = {(volatile uint32_t *)SPMI_CORE, (volatile uint32_t *)SPMI_CNFG, 0};
static int pon = -1, up = -1, memory = -1;           // memory: the one that survives a restart, if this side may write it
static int charger_wait;                             // switched on by the charger and no working Android: wait for power
static void find_keys(void) {
  const uint32_t version = arbiter.core[0], apids = arbiter.core[BR_FEATURES / 4] & BR_FEATURES_APIDS_MASK;
  if (version < BR_VERSION_V7_MIN || version >= BR_VERSION_V8_MIN || !apids || apids > 1024) return;
  for (uint32_t i = 0; i < apids; ++i) {   // the first one that serves the peripheral, replaced by one of this side's
    const uint32_t entry = arbiter.core[(BR_APID_MAP + 4 * i) / 4], ppid = entry >> 8 & 0xfff;
    const int mine = !(arbiter.cnfg[i] & 7);
    if (entry && ppid == PON && (pon < 0 || mine)) pon = (int)i;
    if (entry && ppid == VOLUME_UP_GPIO && (up < 0 || mine)) up = (int)i;
    if (entry && ppid == BR_SDAM_PPID && mine) memory = (int)i;
  }
}
static unsigned keys(void) {   // a key that cannot be read is not down
#ifdef START_TEST_CHOICE   // the check's: let go, then this one held
  static unsigned asked;
  return ++asked > 5 ? 1u << START_TEST_CHOICE : 0;
#endif
  uint8_t value = 0;
  unsigned down = 0;
  if (pon >= 0 && !br_read8((volatile uint32_t *)SPMI_OBSRVR, &arbiter, pon, RT_STS, &value))
    down |= (value & POWER_BIT ? SM_KEY_POWER : 0) | (value & DOWN_BIT ? SM_KEY_DOWN : 0);
  if (up >= 0 && !br_read8((volatile uint32_t *)SPMI_OBSRVR, &arbiter, up, RT_STS, &value) && !(value & 1)) down |= SM_KEY_UP;
  if (charger_wait && down == SM_KEY_POWER) down = SM_KEY_UP;   // the power key starts macOS when no Android charger took over
  return down;
}

// ---- the menu's time, and the touch screen's pins
static const struct sm_panel panel = {(volatile unsigned *)PANEL_BASE, SM_HEIGHT};
static struct sm_state state;
static uint64_t step_ticks, next;
static int finger = SM_NO_FINGER, chosen;
static int step(void) {                    // if it is time for one
  if (!chosen && ticks() >= next) {
    next = ticks() + step_ticks;
    chosen = sm_step(&state, &panel, keys(), finger);
  }
  return chosen;
}
static volatile uint32_t *const pins = (volatile uint32_t *)TLMM_BASE;
static uint32_t *before(enum tp_pin pin) {static uint32_t found[TP_PINS][2]; return found[pin];}
static volatile uint32_t *pin_words(enum tp_pin pin) {return pins + (TOUCH_MISO + pin) * 0x400;}   // 0 what the pin is, 1 its level
#ifdef START_TEST_TOUCH   // the check's: a controller, and later a finger on this system's card
#include "Test/TouchModel.h"
static void test_finger(void) {report(0, 1, reports >= 5 && reports < 10 ? 2 : 3, SM_HEIGHT - 1 - 900, 720 + 720 * START_TEST_TOUCH);}
#else
static void tp_set(enum tp_pin pin, int high) {pin_words(pin)[1] = high ? 2 : 0;}
static unsigned tp_get(enum tp_pin pin) {return pin_words(pin)[1] & 1;}
static void tp_half(void) {for (const uint64_t from = ticks(); ticks() - from < 2;) {}}   // 52 ns at least; the controller takes 9.6 MHz
#endif
static int tp_busy(unsigned ms) {
  for (const uint64_t until = ticks() + ms * (step_ticks / SM_STEP_MS); !step() && ticks() < until;) {}
  return chosen;
}
static void pins_take(void) {
  static const uint8_t level[TP_PINS] = {0, 0, 0, 1};
  for (enum tp_pin pin = 0; pin < TP_PINS; ++pin) {before(pin)[0] = pin_words(pin)[0]; before(pin)[1] = pin_words(pin)[1] & 2;}
  for (int pin = TP_PINS - 1; pin >= 0; --pin) {
    tp_set(pin, level[pin]);
    pin_words(pin)[0] = (before(pin)[0] & ~0x3ffu) | 2 << 6 | (pin == TP_MISO ? 0 : 1 << 9);   // a pin of its own, no pull, 6 mA
  }
}
static void pins_give_back(void) {
  for (enum tp_pin pin = 0; pin < TP_PINS; ++pin) {pin_words(pin)[1] = before(pin)[1]; pin_words(pin)[0] = before(pin)[0];}
}

// ---- what macOS asked for before it restarted
#ifdef START_TEST_CELLS   // the check's: what the two cells hold
static uint8_t cells[2] = {START_TEST_CELLS};
static int cell_read(void *context, unsigned char cell, unsigned char *value) {(void)context; *value = cells[cell - NS_CELL]; return 0;}
static int cell_write(void *context, unsigned char cell, unsigned char value) {(void)context; cells[cell - NS_CELL] = value; return START_TEST_STUCK;}
#else
static int cell_read(void *context, unsigned char cell, unsigned char *value) {
  (void)context;
  return memory < 0 ? 1 : br_read8((volatile uint32_t *)SPMI_OBSRVR, &arbiter, memory, cell, value);
}
static int cell_write(void *context, unsigned char cell, unsigned char value) {
  (void)context;
  return memory < 0 ? 1 : br_write8((volatile uint32_t *)SPMI_CHNLS, memory, cell, value);
}
#endif
static int asked_for(unsigned have) {   // a system of the menu, or -1
#ifdef SPMI_DEVICE
  if (memory >= 0) map(SPMI_CHNLS + (uint64_t)memory * BR_CHNL_APID_STRIDE, BR_CHNL_APID_STRIDE, DEVICE);
#endif
  const struct ns_cells at = {cell_read, cell_write, 0};
  const int system = ns_take(&at) - 1;
  return system >= 0 && have >> system & 1 ? system : -1;
}

// ---- device trees
static uint32_t be32(const void *at) {const uint8_t *p = at; return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];}
static int same(const char *a, const char *b) {while (*a && *a == *b) {++a; ++b;} return *a == *b;}
static int begins(const char *text, const char *with) {while (*with && *text == *with) {++text; ++with;} return !*with;}
static unsigned length(const char *text) {unsigned n = 0; while (text[n]) ++n; return n;}
static uint32_t fdt_bytes(const uint8_t *fdt) {
  const uint32_t bytes = fdt && !((uintptr_t)fdt & 7) && be32(fdt) == 0xd00dfeed ? be32(fdt + 4) : 0;
  return bytes >= 40 && bytes <= MIB2 ? bytes : 0;
}
// Property NAME of the node right below the root whose name begins with NODE; its value's bytes in *BYTES.
static uint8_t *property(const uint8_t *fdt, const char *node, const char *name, uint32_t *bytes) {
  const uint8_t *p = fdt + be32(fdt + 8), *const end = fdt + be32(fdt + 4), *const strings = fdt + be32(fdt + 12);
  int depth = 0, inside = 0;
  while (p + 4 <= end) {
    const uint32_t token = be32(p);
    p += 4;
    if (token == 1) {
      if (++depth == 2) inside = begins((const char *)p, node) && (!p[length(node)] || p[length(node)] == '@');
      p += (length((const char *)p) + 4) & ~3u;
    } else if (token == 2) {
      if (--depth == 1) inside = 0;
    } else if (token == 3) {
      const uint32_t n = be32(p);
      if (n > (uint32_t)(end - p)) return NULL;
      if (inside && depth == 2 && same((const char *)strings + be32(p + 4), name)) {*bytes = n; return (uint8_t *)(uintptr_t)(p + 8);}
      p += 8 + ((n + 3) & ~3u);
    } else if (token != 4) {
      return NULL;
    }
  }
  return NULL;
}
static void put64(uint8_t *at, uint64_t value) {for (unsigned i = 0; i < 8; ++i) at[i] = (uint8_t)(value >> (56 - 8 * i));}
static uint64_t number(const uint8_t *at, uint32_t bytes) {return bytes == 8 ? (uint64_t)be32(at) << 32 | be32(at + 4) : bytes == 4 ? be32(at) : 0;}

// What the bootloader told Android's first program, in a block behind the ramdisks: size, checksum, "#BOOTCONFIG\n".
static const char *boot_config(const uint8_t *fdt, uint32_t *bytes) {
  uint32_t n = 0, m = 0;
  const uint8_t *start = property(fdt, "chosen", "linux,initrd-start", &n), *end = property(fdt, "chosen", "linux,initrd-end", &m);
  if (!start || !end) return NULL;
  const uint64_t from = number(start, n), to = number(end, m);
  if (from < 0x80000000ull || to <= from + 20 || to > 0x100000000ull) return NULL;
  map(to - 20, 20, WRITE_BACK);
  const char *mark = (const char *)(uintptr_t)(to - 12), *want = "#BOOTCONFIG\n";
  for (unsigned i = 0; i < 12; ++i) if (mark[i] != want[i]) return NULL;
  const uint8_t *size = (const uint8_t *)(uintptr_t)(to - 20);
  *bytes = size[0] | size[1] << 8 | size[2] << 16 | (uint32_t)size[3] << 24;
  if (*bytes > 0x8000 || *bytes > to - 20 - from) return NULL;
  map(to - 20 - *bytes, *bytes, WRITE_BACK);
  return (const char *)(uintptr_t)(to - 20 - *bytes);
}
// Switched on by the charger, with nobody there to choose: Android shows the battery.
static int charging(const char *text, uint32_t bytes) {
  static const char mode[] = "androidboot.mode", value[] = "charger";
  for (uint32_t i = 0; text && i + sizeof mode + sizeof value <= bytes; ++i) {
    if (!begins(text + i, mode)) continue;
    uint32_t j = i + sizeof mode - 1;
    while (j < bytes && (text[j] == ' ' || text[j] == '=' || text[j] == '"')) ++j;
    if (j + sizeof value - 1 <= bytes && begins(text + j, value)) return 1;
  }
  return 0;
}
// ---- what can be started
static int is_image(const uint8_t *at) {return at[56] == 'A' && at[57] == 'R' && at[58] == 'M' && at[59] == 0x64;}
static int inside(const struct start_part *part) {
  return part->bytes && part->at >= 0x1000 && part->at < start_table.bytes && part->bytes <= start_table.bytes - part->at;
}

// 0 GB single-system installs keep Android's boot image for charging only; they mark it in about.
static int charger_only_about(void) {
  if (!inside(&start_table.about)) return 0;
  const uint8_t *p = (const uint8_t *)_head + start_table.about.at;
  static const char key[] = "\"charger_only\"";
  for (uint32_t i = 0; i + sizeof key + 4 <= start_table.about.bytes; ++i) {
    if (memcmp(p + i, key, sizeof key - 1)) continue;
    uint32_t j = i + sizeof key - 1;
    while (j < start_table.about.bytes && (p[j] == ' ' || p[j] == ':' || p[j] == '\t')) ++j;
    if (j + 4 <= start_table.about.bytes && !memcmp(p + j, "true", 4)) return 1;
  }
  return 0;
}

struct entry {uint64_t at, fdt;};
static int android(struct entry *entry) {
  uint8_t *from = (uint8_t *)_head + start_table.android.at;
  map((uintptr_t)from, 4096, WRITE_BACK);
  if (!is_image(from)) return 0;
  const uint64_t to = ((uintptr_t)from + MIB2 - 1) & ~(MIB2 - 1);
  if (to != (uintptr_t)from) {   // start_image.py leaves room for the way up
    map((uintptr_t)from, start_table.android.bytes + MIB2, WRITE_BACK);
    for (uint64_t i = start_table.android.bytes & ~15ull; i; i -= 16) {   // from the end: it may overlap
      *(uint64_t *)(to + i - 8) = *(uint64_t *)(from + i - 8);
      *(uint64_t *)(to + i - 16) = *(uint64_t *)(from + i - 16);
    }
    clean((uintptr_t)from, start_table.android.bytes + MIB2);
  } else clean((uintptr_t)from, 4096);
  entry->at = to;
  return 1;
}

static struct inf inflater;
static uint32_t text(uint8_t *to, uint32_t at, uint32_t room, const char *from, uint32_t bytes) {   // room for a zero stays
  for (uint32_t i = 0; i < bytes && from[i] && at + 1 < room; ++i) to[at++] = (uint8_t)from[i];
  return at;
}
// start_image.py left room in the device tree for each of these.
static int fill_tree(uint8_t *tree, const uint8_t *given, const char *wish) {
  uint32_t n = 0, m = 0, at = 0;
  uint8_t *start = property(tree, "chosen", "linux,initrd-start", &n), *end = property(tree, "chosen", "linux,initrd-end", &m);
  if (!start || !end || n != 8 || m != 8) return 0;
  put64(start, (uintptr_t)_head + start_table.initrd.at);
  put64(end, (uintptr_t)_head + start_table.initrd.at + start_table.initrd.bytes);
  uint8_t *line = property(tree, "chosen", "bootargs", &n);
  if (!line || n < sizeof start_table.cmdline) return 0;
  memset(line, 0, n);
  text(line, text(line, 0, n, start_table.cmdline, sizeof start_table.cmdline), n, wish, length(wish));
  uint8_t *memory = property(tree, "memory", "reg", &n), *found = property(given, "memory", "reg", &m);
  if (!memory || !found || m > n || m < 16) return 0;
  memset(memory, 0, n);
  memcpy(memory, found, m);
  // for the installer's log: how the bootloader starts Android
  uint32_t bytes = 0;
  const uint8_t *words = property(given, "chosen", "bootargs", &m);
  if ((line = property(tree, "chosen", "liuqin,abl-bootargs", &n)) && words) text(line, 0, n, (const char *)words, m);
  const char *config = boot_config(given, &bytes);
  if ((line = property(tree, "chosen", "liuqin,abl-bootconfig", &n)) && config) at = text(line, at, n, config, bytes);
  return 1;
}
static int setup(struct entry *entry, const uint8_t *given, const char *wish) {
  const struct start_table *t = &start_table;
  uint8_t *image = (uint8_t *)LINUX_BASE;
  if (!given || t->linuxImage < 4096 || t->linuxImage > LINUX_TOP - LINUX_BASE - 2 * MIB2 || t->dtb.bytes > MIB2) return 0;
  map((uintptr_t)_head + t->linux.at, t->linux.bytes, WRITE_BACK);
  map((uintptr_t)_head + t->dtb.at, t->dtb.bytes, WRITE_BACK);
  map(LINUX_BASE, t->linuxImage, WRITE_BACK);
  if (inf_gunzip(&inflater, (const uint8_t *)_head + t->linux.at, t->linux.bytes, image, t->linuxImage) != t->linuxImage || !is_image(image)) return 0;
  // The header says how much the kernel needs behind its first byte; the device tree goes above that.
  const uint64_t needs = *(const uint64_t *)(image + 16);
  uint8_t *tree = (uint8_t *)(uintptr_t)(LINUX_BASE + ((needs + MIB2 - 1) & ~(MIB2 - 1)));
  if (needs < t->linuxImage || (uintptr_t)tree + MIB2 > LINUX_TOP) return 0;
  map((uintptr_t)tree, MIB2, WRITE_BACK);
  memcpy(tree, (const uint8_t *)_head + t->dtb.at, t->dtb.bytes);
  if (fdt_bytes(tree) != t->dtb.bytes || !fill_tree(tree, given, wish)) return 0;
  clean((uintptr_t)_head + t->linux.at, t->linux.bytes);
  clean(LINUX_BASE, t->linuxImage);
  clean((uintptr_t)tree, t->dtb.bytes);
  entry->at = LINUX_BASE; entry->fdt = (uintptr_t)tree;
  return 1;
}

struct entry start_main(uint64_t fdt, uint64_t base) {
  struct entry entry = {base + start_table.macos.at, fdt};
  if (start_table.magic != START_MAGIC) return entry;
  const int android_part = inside(&start_table.android);
  const int android_charger_only = android_part && charger_only_about();
  unsigned have = 1u << SM_MACOS;
  if (android_part && !android_charger_only) have |= 1u << SM_ANDROID;
  if (inside(&start_table.linux) && inside(&start_table.initrd) && inside(&start_table.dtb)) have |= 1u << SM_SETUP;

  map(base, (uintptr_t)stage_end - base, WRITE_BACK);
  map(PANEL_BASE, PANEL_BYTES, WRITE_COMBINE);
#ifdef SPMI_DEVICE
  map(SPMI_CORE, SPMI_OBSRVR + 0x8000 - SPMI_CORE, DEVICE);
#endif
  const uint8_t *given = (const uint8_t *)fdt;
  if (fdt < 0x80000000ull || fdt >= 0x100000000ull) given = NULL;
  else map(fdt, MIB2, WRITE_BACK);
  mmu_on();
  if (!fdt_bytes(given)) given = NULL;

  uint32_t bytes = 0, more = 0;
  int charger = 0;
  if (given) {
    const char *config = boot_config(given, &bytes), *line = (const char *)property(given, "chosen", "bootargs", &more);
    charger = charging(config, bytes) || charging(line, more);
  }
  if (charger && android_part && android(&entry)) return entry;
  if (have == 1u << SM_MACOS && !charger) return entry;   // nothing to choose from, except that a charger start waits
  charger_wait = charger;

  uint64_t hertz;
  __asm__("mrs %0, cntfrq_el0" : "=r"(hertz));
  step_ticks = hertz / 1000 * SM_STEP_MS;
  find_keys();
  sm_begin(&state, &panel, have);
  const int asked = asked_for(have);
  if (asked >= 0) sm_choose(&state, &panel, asked);
  else {
    map(TLMM_BASE + TOUCH_MISO * 0x1000, TP_PINS * 0x1000, DEVICE);
    next = ticks();
    pins_take();
#ifdef START_TEST_TOUCH
    model_power_on(); fingers = test_finger;
#endif
    const int touched = !touch_begin(touch_firmware, (size_t)(touch_firmware_end - touch_firmware));   // the keys count meanwhile
    if (touched) sm_draw(&panel, &smNoteTouch);
    while (!step()) {
      unsigned x = 0, y = 0;
      if (touched) finger = touch_finger(&x, &y) ? sm_card(&state, x, y) : SM_NO_FINGER;
      while (ticks() < next) {}
    }
    pins_give_back();
  }
  static const struct sm_picture *const said[SM_SYSTEMS] = {&smNoteMacos, &smNoteAndroid, &smNoteSetup};
  sm_draw(&panel, said[state.chosen]);
  if ((state.chosen == SM_ANDROID && !android(&entry)) || (state.chosen == SM_SETUP && !setup(&entry, given, asked < 0 ? "" : " liuqin.wish=update"))) {
    sm_draw(&panel, &smNoteFailed);
    for (next = ticks() + 3 * hertz; ticks() < next;) {}
    entry.at = base + start_table.macos.at; entry.fdt = fdt;
  }
  return entry;
}
