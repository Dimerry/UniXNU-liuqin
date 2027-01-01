/** @file
  Memory map of the Xiaomi Pad 6 Pro (liuqin, Qualcomm SM8475, 16GB variant).

  Low DDR reservations cross-checked against stock HyperOS uefiplat.cfg
  (OS3.0.7.0.VMYCNXM, MaxMemoryRegions 74). With LIUQIN_VENDOR_HW=0 (no vendor
  RamManagerDxe), high DRAM banks are declared directly so DarwinBoot can
  allocate its contiguous XNU kernel window.

  The low bank is the 12 GB tablet's: /proc/iomem of a 16 GB tablet lists the same
  ranges there as System RAM. Nobody has started this map on a tablet yet.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/
#include <Library/MemoryMapLib.h>

STATIC
EFI_MEMORY_REGION_DESCRIPTOR
gMemoryDescriptor[] = {
  // Name,                Address,     Length,      HobOption, ResourceType, ResourceAttribute, MemoryType, ArmAttribute

  // Low DDR Regions (0x80000000 .. 0x100000000)
  {"HYP",                 0x80000000,  0x00600000,  AddMem,    MEM_RES,      SYS_MEM_CAP,       Reserv,     NS_DEVICE},
  {"DT BLOB",             0x80600000,  0x00040000,  AddMem,    MEM_RES,      SYS_MEM_CAP,       Reserv,     WRITE_BACK_XN},
  {"XBL RAMDUMP",         0x80640000,  0x001C0000,  AddMem,    MEM_RES,      UNCACHEABLE,       Conv,       UNCACHED_UNBUFFERED_XN},
  {"AOP",                 0x80800000,  0x000A0000,  AddMem,    MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"SMEM",                0x80900000,  0x00200000,  AddMem,    MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"CUCP FW",             0x80B00000,  0x00100000,  AddMem,    MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  // The regions marked "HLOS" are the ones the tablet's Android lists as System RAM in /proc/iomem: memory that
  // the hypervisor and the secure world leave to the operating system. The one at 0x8BC00000 is the modem's, which a Wi-Fi tablet
  // has none of. Everything that a processor of the chip runs from, the firmware and the panel's picture stay reserved.
  {"PIL Reserved",        0x85200000,  0x06A00000,  AddMem,    MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"HLOS Modem",          0x8BC00000,  0x13200000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       Conv,       WRITE_BACK_XN},
  {"PIL Reserved 2",      0x9EE00000,  0x02600000,  AddMem,    MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"Display Demura",      0xA1400000,  0x02B00000,  AddMem,    MEM_RES,      SYS_MEM_CAP,       Reserv,     WRITE_THROUGH_XN},
  {"DBI Dump",            0xA6000000,  0x00F00000,  NoHob,     MMAP_IO,      INITIALIZED,       Conv,       UNCACHED_UNBUFFERED_XN},
  {"FD Reserved",         0xA7000000,  0x00100000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       BsData,     WRITE_BACK},
  {"UEFI FD",             0xA7100000,  0x00300000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       BsData,     WRITE_BACK},
  {"UEFI FD Reserved",    0xA7400000,  0x00200000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       BsData,     WRITE_BACK},
  {"Info Blk",            0xA7601000,  0x00001000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       RtData,     WRITE_BACK_XN},
  {"MMU PageTables",      0xA7602000,  0x00003000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       BsData,     WRITE_BACK_XN},
  {"Log Buffer",          0xA7605000,  0x00008000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       RtData,     WRITE_BACK_XN},
  {"UEFI Stack",          0xA760D000,  0x00040000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       BsData,     WRITE_BACK_XN},
  {"SEC Heap",            0xA764D000,  0x0008C000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       BsData,     WRITE_BACK_XN},
  {"Sched Heap",          0xA76D9000,  0x00400000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       BsData,     WRITE_BACK_XN},
  {"FV Region",           0xA7AD9000,  0x00400000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       BsData,     WRITE_BACK_XN},
  {"UEFI RESV",           0xA7ED9000,  0x00127000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       BsData,     WRITE_BACK_XN},
  {"Kernel",              0xA8000000,  0x10000000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       Reserv,     WRITE_BACK_XN},
  {"Display Reserved",    0xB8000000,  0x02B00000,  AddMem,    MEM_RES,      SYS_MEM_CAP,       Reserv,     WRITE_THROUGH_XN},
  {"HLOS Middle",         0xBB000000,  0x25000000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       Conv,       WRITE_BACK_XN},
  {"VM PIL",              0xE0000000,  0x00B00000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       Reserv,     WRITE_BACK_XN},
  {"HLOS Trusted UI",     0xE0B00000,  0x04A00000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       Conv,       WRITE_BACK_XN},
  {"VM Rings",            0xE5500000,  0x00200000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       Reserv,     WRITE_BACK_XN},
  {"HLOS Low",            0xE5700000,  0x03100000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       Conv,       WRITE_BACK_XN},
  {"TZ STATS",            0xE8800000,  0x01000000,  AddMem,    MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"QTEE",                0xE9B00000,  0x00500000,  AddMem,    MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"TZApps Reserved",     0xEA000000,  0x07400000,  AddMem,    MEM_RES,      UNCACHEABLE,       Reserv,     UNCACHED_UNBUFFERED_XN},
  {"HLOS High",           0xF1400000,  0x06C00000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       Conv,       WRITE_BACK_XN},
  {"Audio DMA",           0xF8000000,  0x00100000,  AddMem,    MEM_RES,      SYS_MEM_CAP,       Reserv,     WRITE_BACK_XN},
  {"DXE Heap",            0xF8100000,  0x07B00000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       Conv,       WRITE_BACK_XN},

  // High DRAM Regions (16 GB): 0x800000000..0xB80000000 = 14.00 GiB, as the owner of a 16 GB + 512 GB CSOT tablet read it in
  // /proc/iomem (issue #40). Android has no System RAM there in 0x835300000..0x835900000 and 0x837700000..0x840000000: memory that
  // the hypervisor keeps. DarwinBoot cleans the cache over all of the window that is not reserved here right before it enters the
  // kernel, and an 8 GB tablet stopped there on such a page. Where the ranges begin differs between versions of HyperOS, so that
  // everything from 0x834000000 to 0x840000000 stays reserved, 192 MiB with 19 MiB in front of the first one.
  {"DRAM High Low",       0x800000000, 0x34000000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       Conv,       WRITE_BACK_XN},
  {"HYP Reserved",        0x834000000, 0x0C000000,  AddMem,    SYS_MEM,      SYS_MEM_CAP,       Reserv,     WRITE_BACK_XN},
  {"DRAM High Main",      0x840000000, 0x340000000, AddMem,    SYS_MEM,      SYS_MEM_CAP,       Conv,       WRITE_BACK_XN},

  // Other Memory Regions
  {"IMEM Base",           0x14680000,  0x0002A000,  NoHob,     MMAP_IO,      INITIALIZED,       Conv,       NS_DEVICE},
  {"IMEM Cookie Base",    0x146AA000,  0x00016000,  AddDev,    MMAP_IO,      INITIALIZED,       Conv,       NS_DEVICE},

  // Register Regions
  {"IPC_ROUTER_TOP",      0x00400000,  0x00100000,  AddDev,    MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"SECURITY CONTROL",    0x00780000,  0x00007000,  AddDev,    MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"QUP",                 0x00800000,  0x00300000,  AddDev,    MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"PRNG_CFG_PRNG",       0x010C0000,  0x0000C000,  AddDev,    MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"CRYPTO0 CRYPTO",      0x01DC0000,  0x00040000,  AddDev,    MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"TCSR_TCSR_REGS",      0x01FC0000,  0x00030000,  AddDev,    MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"PERIPH_SS",           0x08800000,  0x00100000,  AddDev,    MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"USB",                 0x0A600000,  0x00200000,  AddDev,    MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"AOSS",                0x0B000000,  0x04000000,  AddDev,    MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"TLMM",                0x0F000000,  0x01000000,  AddDev,    MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"SMMU",                0x15000000,  0x00200000,  AddDev,    MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE},
  {"APSS_HM",             0x17000000,  0x02000000,  AddDev,    MMAP_IO,      UNCACHEABLE,       MmIO,       NS_DEVICE}
};

VOID
GetMemoryMap (
  OUT EFI_MEMORY_REGION_DESCRIPTOR **MemoryDescriptor,
  OUT UINT8                         *MemoryDescriptorCount)
{
  *MemoryDescriptor      = gMemoryDescriptor;
  *MemoryDescriptorCount = ARRAY_SIZE (gMemoryDescriptor);
}
