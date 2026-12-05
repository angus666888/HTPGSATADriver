// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Angus. All rights reserved.
// Any derivative work or reference must remain open-source under GPLv3 and retain author attribution.
//
//  HTPGAHCIRegs.hpp
//  HTPGSATADriver
//
//  AHCI 1.3.1 register definitions, FIS structures, ATA opcodes,
//  and shared kernel/user-space IOUserClient ABI.
//

#ifndef HTPGAHCIRegs_hpp
#define HTPGAHCIRegs_hpp

#include <stdint.h>

#pragma mark - Driver Constants

#define HTPG_DRIVER_VERSION_STRING  "1.0.0"
#define HTPG_MAX_PORTS              32
#define HTPG_MAX_CMD_SLOTS          32
#define HTPG_MAX_PRDT_ENTRIES       128
#define HTPG_CMD_TBL_STRIDE         2304   // 0x80 + 128*16 = 2176, rounded up to 128B alignment
#define HTPG_SECTOR_SIZE_DEFAULT    512

// UserClient ABI magic/version
#define HTPG_UC_ABI_VERSION         2

#pragma mark - PCI Configuration Space (Intel PCH AHCI)

#define HTPG_PCI_REG_MAP            0x90   // Address Map Register (Intel PCH)
#define HTPG_PCI_REG_PCS            0x92   // Port Control and Status (Intel PCH, 16-bit)

// PCI Express Capability offsets & ASPM bits
#define HTPG_PCIE_CAP_LINK_CAP      0x0C   // Link Capabilities (32-bit)
#define HTPG_PCIE_CAP_LINK_CTL      0x10   // Link Control (16-bit)
#define HTPG_PCIE_LCAP_ASPM_SHIFT   10
#define HTPG_PCIE_LCAP_ASPM_MASK    (0x3U << 10)  // 1=L0s, 2=L1, 3=L0s+L1
#define HTPG_PCIE_LCAP_CLKPM        (1U << 18)    // Clock Power Management Supported
#define HTPG_PCIE_LCTL_ASPM_MASK    0x0003U
#define HTPG_PCIE_LCTL_CLKPM        (1U << 8)     // Enable Clock Power Management (CLKREQ#)
#define HTPG_ASPM_NOT_SUPPORTED     0xFFU

#pragma mark - AHCI Generic Host Control Registers (BAR5 / ABAR)

#define AHCI_REG_CAP                0x00   // Host Capabilities
#define AHCI_REG_GHC                0x04   // Global Host Control
#define AHCI_REG_IS                 0x08   // Interrupt Status
#define AHCI_REG_PI                 0x0C   // Ports Implemented
#define AHCI_REG_VS                 0x10   // Version
#define AHCI_REG_CCC_CTL            0x14   // Command Completion Coalescing Control
#define AHCI_REG_CCC_PORTS          0x18   // Command Completion Coalescing Ports
#define AHCI_REG_EM_LOC             0x1C   // Enclosure Management Location
#define AHCI_REG_EM_CTL             0x20   // Enclosure Management Control
#define AHCI_REG_CAP2               0x24   // Host Capabilities Extended
#define AHCI_REG_BOHC               0x28   // BIOS/OS Handoff Control and Status

// CAP bits
#define AHCI_CAP_NP_MASK            0x0000001FU  // Number of Ports (0-based)
#define AHCI_CAP_SXS                (1U << 5)    // Supports External SATA
#define AHCI_CAP_EMS                (1U << 6)    // Enclosure Management Supported
#define AHCI_CAP_CCCS               (1U << 7)    // Command Completion Coalescing Supported
#define AHCI_CAP_NCS_SHIFT          8
#define AHCI_CAP_NCS_MASK           0x00001F00U  // Number of Command Slots (0-based)
#define AHCI_CAP_PSC                (1U << 13)   // Partial State Capable
#define AHCI_CAP_SSC                (1U << 14)   // Slumber State Capable
#define AHCI_CAP_PMD                (1U << 15)   // PIO Multiple DRQ Block
#define AHCI_CAP_FBSS               (1U << 16)   // FIS-based Switching Supported
#define AHCI_CAP_SPM                (1U << 17)   // Supports Port Multiplier
#define AHCI_CAP_SAM                (1U << 18)   // Supports AHCI Mode Only
#define AHCI_CAP_ISS_SHIFT          20
#define AHCI_CAP_ISS_MASK           0x00F00000U  // Interface Speed Support
#define AHCI_CAP_SCLO               (1U << 24)   // Supports Command List Override
#define AHCI_CAP_SAL                (1U << 25)   // Supports Activity LED
#define AHCI_CAP_SALP               (1U << 26)   // Supports Aggressive Link Power Management
#define AHCI_CAP_SSS                (1U << 27)   // Supports Staggered Spin-up
#define AHCI_CAP_SMPS               (1U << 28)   // Supports Mechanical Presence Switch
#define AHCI_CAP_SSNTF              (1U << 29)   // Supports SNotification Register
#define AHCI_CAP_SNCQ               (1U << 30)   // Supports Native Command Queuing
#define AHCI_CAP_S64A               (1U << 31)   // Supports 64-bit Addressing

// CAP2 bits
#define AHCI_CAP2_BOH               (1U << 0)    // BIOS/OS Handoff
#define AHCI_CAP2_NVMP              (1U << 1)    // NVMHCI Present
#define AHCI_CAP2_APST              (1U << 2)    // Automatic Partial to Slumber Transitions
#define AHCI_CAP2_SDS               (1U << 3)    // Supports Device Sleep
#define AHCI_CAP2_SADM              (1U << 4)    // Supports Aggressive Device Sleep Management
#define AHCI_CAP2_DESO              (1U << 5)    // DevSleep Entrance from Slumber Only

// GHC bits
#define AHCI_GHC_HR                 (1U << 0)    // HBA Reset
#define AHCI_GHC_IE                 (1U << 1)    // Interrupt Enable
#define AHCI_GHC_MRSM               (1U << 2)    // MSI Revert to Single Message
#define AHCI_GHC_AE                 (1U << 31)   // AHCI Enable

// BOHC bits
#define AHCI_BOHC_BOS               (1U << 0)    // BIOS Owned Semaphore
#define AHCI_BOHC_OOS               (1U << 1)    // OS Owned Semaphore
#define AHCI_BOHC_SOOE              (1U << 2)    // SMI on OS Ownership Change Enable
#define AHCI_BOHC_OOC               (1U << 3)    // OS Ownership Change
#define AHCI_BOHC_BB                (1U << 4)    // BIOS Busy

#pragma mark - Per-Port Registers (0x100 + port * 0x80)

#define AHCI_PORT_BASE(p)           (0x100U + ((uint32_t)(p) * 0x80U))

#define AHCI_PxCLB                  0x00   // Command List Base Address (lower 32)
#define AHCI_PxCLBU                 0x04   // Command List Base Address (upper 32)
#define AHCI_PxFB                   0x08   // FIS Base Address (lower 32)
#define AHCI_PxFBU                  0x0C   // FIS Base Address (upper 32)
#define AHCI_PxIS                   0x10   // Interrupt Status
#define AHCI_PxIE                   0x14   // Interrupt Enable
#define AHCI_PxCMD                  0x18   // Command and Status
#define AHCI_PxTFD                  0x20   // Task File Data
#define AHCI_PxSIG                  0x24   // Signature
#define AHCI_PxSSTS                 0x28   // SATA Status (SCR0: SStatus)
#define AHCI_PxSCTL                 0x2C   // SATA Control (SCR2: SControl)
#define AHCI_PxSERR                 0x30   // SATA Error (SCR1: SError)
#define AHCI_PxSACT                 0x34   // SATA Active (SCR3: SActive)
#define AHCI_PxCI                   0x38   // Command Issue
#define AHCI_PxSNTF                 0x3C   // SATA Notification (SCR4: SNotification)
#define AHCI_PxFBS                  0x40   // FIS-based Switching Control
#define AHCI_PxDEVSLP               0x44   // Device Sleep

// PxIS / PxIE bits
#define AHCI_PxINT_DHRS             (1U << 0)    // Device to Host Register FIS
#define AHCI_PxINT_PSS              (1U << 1)    // PIO Setup FIS
#define AHCI_PxINT_DSS              (1U << 2)    // DMA Setup FIS
#define AHCI_PxINT_SDBS             (1U << 3)    // Set Device Bits FIS (NCQ completion)
#define AHCI_PxINT_UFS              (1U << 4)    // Unknown FIS
#define AHCI_PxINT_DPS              (1U << 5)    // Descriptor Processed
#define AHCI_PxINT_PCS              (1U << 6)    // Port Connect Change Status
#define AHCI_PxINT_DMPS             (1U << 7)    // Device Mechanical Presence Status
#define AHCI_PxINT_PRCS             (1U << 22)   // PhyRdy Change Status
#define AHCI_PxINT_IPMS             (1U << 23)   // Incorrect Port Multiplier Status
#define AHCI_PxINT_OFS              (1U << 24)   // Overflow Status
#define AHCI_PxINT_INFS             (1U << 26)   // Interface Non-fatal Error Status
#define AHCI_PxINT_IFS              (1U << 27)   // Interface Fatal Error Status
#define AHCI_PxINT_HBDS             (1U << 28)   // Host Bus Data Error Status
#define AHCI_PxINT_HBFS             (1U << 29)   // Host Bus Fatal Error Status
#define AHCI_PxINT_TFES             (1U << 30)   // Task File Error Status
#define AHCI_PxINT_CPDS             (1U << 31)   // Cold Port Detect Status

#define AHCI_PxIE_DEFAULT           (AHCI_PxINT_DHRS | AHCI_PxINT_PSS | AHCI_PxINT_DSS | \
                                     AHCI_PxINT_SDBS | AHCI_PxINT_PCS | AHCI_PxINT_PRCS | \
                                     AHCI_PxINT_OFS  | AHCI_PxINT_IFS | AHCI_PxINT_HBDS | \
                                     AHCI_PxINT_HBFS | AHCI_PxINT_TFES)

#define AHCI_PxINT_FATAL            (AHCI_PxINT_TFES | AHCI_PxINT_HBFS | AHCI_PxINT_HBDS | \
                                     AHCI_PxINT_IFS  | AHCI_PxINT_OFS)

#define AHCI_PxINT_HOTPLUG          (AHCI_PxINT_PCS | AHCI_PxINT_PRCS)

// PxCMD bits
#define AHCI_PxCMD_ST               (1U << 0)    // Start
#define AHCI_PxCMD_SUD              (1U << 1)    // Spin-Up Device
#define AHCI_PxCMD_POD              (1U << 2)    // Power On Device
#define AHCI_PxCMD_CLO              (1U << 3)    // Command List Override
#define AHCI_PxCMD_FRE              (1U << 4)    // FIS Receive Enable
#define AHCI_PxCMD_CCS_SHIFT        8
#define AHCI_PxCMD_CCS_MASK         0x00001F00U  // Current Command Slot
#define AHCI_PxCMD_MPSS             (1U << 13)   // Mechanical Presence Switch State
#define AHCI_PxCMD_FR               (1U << 14)   // FIS Receive Running
#define AHCI_PxCMD_CR               (1U << 15)   // Command List Running
#define AHCI_PxCMD_CPS              (1U << 16)   // Cold Presence State
#define AHCI_PxCMD_PMA              (1U << 17)   // Port Multiplier Attached
#define AHCI_PxCMD_HPCP             (1U << 18)   // Hot Plug Capable Port
#define AHCI_PxCMD_MPSP             (1U << 19)   // Mechanical Presence Switch Attached
#define AHCI_PxCMD_CPD              (1U << 20)   // Cold Presence Detection
#define AHCI_PxCMD_ESP              (1U << 21)   // External SATA Port
#define AHCI_PxCMD_FBSCP            (1U << 22)   // FIS-based Switching Capable Port
#define AHCI_PxCMD_APSTE            (1U << 23)   // Automatic Partial to Slumber Transitions Enabled
#define AHCI_PxCMD_ATAPI            (1U << 24)   // Device is ATAPI
#define AHCI_PxCMD_DLAE             (1U << 25)   // Drive LED on ATAPI Enable
#define AHCI_PxCMD_ALPE             (1U << 26)   // Aggressive Link Power Management Enable
#define AHCI_PxCMD_ASP              (1U << 27)   // Aggressive Slumber / Partial (1=Slumber, 0=Partial)
#define AHCI_PxCMD_ICC_SHIFT        28
#define AHCI_PxCMD_ICC_MASK         0xF0000000U
#define AHCI_PxCMD_ICC_ACTIVE       (1U << 28)
#define AHCI_PxCMD_ICC_PARTIAL      (2U << 28)
#define AHCI_PxCMD_ICC_SLUMBER      (6U << 28)
#define AHCI_PxCMD_ICC_DEVSLP       (8U << 28)

// PxTFD bits
#define AHCI_PxTFD_ERR              (1U << 0)    // Error
#define AHCI_PxTFD_DRQ              (1U << 3)    // Data Request
#define AHCI_PxTFD_BSY              (1U << 7)    // Busy

// PxSIG values
#define AHCI_SIG_ATA                0x00000101U  // SATA drive
#define AHCI_SIG_ATAPI              0xEB140101U  // SATAPI drive
#define AHCI_SIG_SEMB               0xC33C0101U  // Enclosure management bridge
#define AHCI_SIG_PM                 0x96690101U  // Port multiplier

// PxSSTS (SStatus) fields
#define AHCI_SSTS_DET_MASK          0x0000000FU
#define AHCI_SSTS_DET_NONE          0x0U         // No device, no Phy
#define AHCI_SSTS_DET_PRESENT_NOPHY 0x1U         // Device present, no Phy
#define AHCI_SSTS_DET_ESTABLISHED   0x3U         // Device present and Phy established
#define AHCI_SSTS_DET_OFFLINE       0x4U         // Phy offline

#define AHCI_SSTS_SPD_SHIFT         4
#define AHCI_SSTS_SPD_MASK          0x000000F0U  // 1=Gen1(1.5G), 2=Gen2(3G), 3=Gen3(6G)

#define AHCI_SSTS_IPM_SHIFT         8
#define AHCI_SSTS_IPM_MASK          0x00000F00U  // 1=Active, 2=Partial, 6=Slumber, 8=DevSlp

// PxSCTL (SControl) fields
#define AHCI_SCTL_DET_MASK          0x0000000FU
#define AHCI_SCTL_DET_NONE          0x0U
#define AHCI_SCTL_DET_RESET         0x1U         // Perform COMRESET
#define AHCI_SCTL_DET_DISABLE       0x4U         // Disable SATA interface / PHY offline

#define AHCI_SCTL_IPM_SHIFT         8
#define AHCI_SCTL_IPM_MASK          0x00000F00U
#define AHCI_SCTL_IPM_ALL_ALLOWED   (0x0U << 8)  // Allow Partial & Slumber
#define AHCI_SCTL_IPM_NO_PARTIAL    (0x1U << 8)
#define AHCI_SCTL_IPM_NO_SLUMBER    (0x2U << 8)
#define AHCI_SCTL_IPM_NONE          (0x3U << 8)  // Disable Partial & Slumber

// PxSERR bits
#define AHCI_SERR_ERR_C             (1U << 9)    // Persistent Communication / Data Integrity Error
#define AHCI_SERR_DIAG_N            (1U << 16)   // PhyRdy Change
#define AHCI_SERR_DIAG_C            (1U << 21)   // CRC Error
#define AHCI_SERR_DIAG_X            (1U << 26)   // Exchanged (COMINIT received)

// PxDEVSLP bits
#define AHCI_DEVSLP_ADSE            (1U << 0)    // Aggressive Device Sleep Enable
#define AHCI_DEVSLP_DSP             (1U << 1)    // Device Sleep Present
#define AHCI_DEVSLP_DETO_SHIFT      2
#define AHCI_DEVSLP_MDAT_SHIFT      10
#define AHCI_DEVSLP_DITO_SHIFT      15
#define AHCI_DEVSLP_DM_SHIFT        25

#pragma mark - FIS & AHCI DMA Structures

#define FIS_TYPE_REG_H2D            0x27
#define FIS_TYPE_REG_D2H            0x34
#define FIS_TYPE_DMA_ACT            0x39
#define FIS_TYPE_DMA_SETUP          0x41
#define FIS_TYPE_DATA               0x46
#define FIS_TYPE_BIST               0x58
#define FIS_TYPE_PIO_SETUP          0x5F
#define FIS_TYPE_DEV_BITS           0xA1

// ATA Command Opcodes
#define ATA_CMD_DSM                 0x06   // Data Set Management (TRIM)
#define ATA_CMD_READ_DMA_EXT        0x25
#define ATA_CMD_WRITE_DMA_EXT       0x35
#define ATA_CMD_READ_FPDMA_QUEUED   0x60   // NCQ Read
#define ATA_CMD_WRITE_FPDMA_QUEUED  0x61   // NCQ Write
#define ATA_CMD_STANDBY_IMMEDIATE   0xE0
#define ATA_CMD_FLUSH_CACHE_EXT     0xEA
#define ATA_CMD_IDENTIFY            0xEC
#define ATA_CMD_SET_FEATURES        0xEF

// ATA SET FEATURES subcommands
#define ATA_FEAT_ENABLE_WCACHE      0x02
#define ATA_FEAT_DISABLE_WCACHE     0x82
#define ATA_FEAT_ENABLE_SATA_FEAT   0x10
#define ATA_FEAT_DISABLE_SATA_FEAT  0x90
#define ATA_SATA_FEAT_DIPM          0x03
#define ATA_SATA_FEAT_DEVSLP        0x09

#pragma pack(push, 1)

struct AHCIFisRegH2D {
    uint8_t  fisType;      // FIS_TYPE_REG_H2D (0x27)
    uint8_t  pmPortAndC;   // [3:0] PM port, [7] 1=Command, 0=Control
    uint8_t  command;      // ATA Command register
    uint8_t  featureLo;    // Feature register [7:0]

    uint8_t  lba0;         // LBA [7:0]
    uint8_t  lba1;         // LBA [15:8]
    uint8_t  lba2;         // LBA [23:16]
    uint8_t  device;       // Device register (0x40 for LBA)

    uint8_t  lba3;         // LBA [31:24]
    uint8_t  lba4;         // LBA [39:32]
    uint8_t  lba5;         // LBA [47:40]
    uint8_t  featureHi;    // Feature register [15:8]

    uint8_t  countLo;      // Count [7:0] (or NCQ tag [7:3])
    uint8_t  countHi;      // Count [15:8]
    uint8_t  icc;          // Isochronous command completion
    uint8_t  control;      // Control register

    uint8_t  reserved[4];
};

struct AHCICmdHeader {
    uint16_t flags;        // [4:0] CFL (in DWORDs), [5] A, [6] W, [7] P, [8] R, [9] B, [10] C, [15:12] PMP
    uint16_t prdtl;        // Physical Region Descriptor Table Length (entries)
    uint32_t prdbc;        // Physical Region Descriptor Byte Count transferred
    uint32_t ctba;         // Command Table Descriptor Base Address (lower 32, 128B aligned)
    uint32_t ctbau;        // Command Table Descriptor Base Address (upper 32)
    uint32_t reserved[4];
};

struct AHCIPrdtEntry {
    uint32_t dba;          // Data Base Address (lower 32, bit 0 must be 0)
    uint32_t dbau;         // Data Base Address (upper 32)
    uint32_t reserved;
    uint32_t dbcAndI;      // [21:0] Byte count - 1 (odd value), [31] Interrupt on Completion
};

struct AHCICmdTable {
    uint8_t       cfis[64];                         // Command FIS
    uint8_t       acmd[16];                         // ATAPI Command
    uint8_t       reserved[48];                     // Reserved
    AHCIPrdtEntry prdt[HTPG_MAX_PRDT_ENTRIES];      // 128 * 16 = 2048 bytes -> total 2176 bytes
    uint8_t       pad[HTPG_CMD_TBL_STRIDE - (128 + HTPG_MAX_PRDT_ENTRIES * 16)];
};

#pragma pack(pop)

static_assert(sizeof(AHCIFisRegH2D) == 20, "AHCIFisRegH2D must be 20 bytes");
static_assert(sizeof(AHCICmdHeader) == 32, "AHCICmdHeader must be 32 bytes");
static_assert(sizeof(AHCIPrdtEntry) == 16, "AHCIPrdtEntry must be 16 bytes");
static_assert(sizeof(AHCICmdTable)  == HTPG_CMD_TBL_STRIDE, "AHCICmdTable stride mismatch");
static_assert((HTPG_CMD_TBL_STRIDE % 128) == 0, "AHCICmdTable must be 128-byte aligned");

// Command Header Flag bits
#define AHCI_CMDH_CFL_H2D           5U          // 20 bytes / 4 = 5 DWORDs
#define AHCI_CMDH_ATAPI             (1U << 5)
#define AHCI_CMDH_WRITE             (1U << 6)
#define AHCI_CMDH_PREFETCH          (1U << 7)
#define AHCI_CMDH_RESET             (1U << 8)
#define AHCI_CMDH_CLEAR_BUSY        (1U << 10)

#pragma mark - Shared UserClient ABI (Kernel <-> CLI)

enum HTPGUserClientSelector : uint32_t {
    kHTPGSelectorGetControllerStatus = 0,
    kHTPGSelectorGetPortStatus       = 1,
    kHTPGSelectorSetControllerPower  = 2,
    kHTPGSelectorSetALPM             = 3,
    kHTPGSelectorRescanPort          = 4,
    kHTPGSelectorEjectPort           = 5,
    kHTPGSelectorSetASPM             = 6,
    kHTPGSelectorCount               = 7
};

enum HTPGPortStateCode : uint32_t {
    kHTPGPortStateDisabled   = 0,
    kHTPGPortStateEmpty      = 1,
    kHTPGPortStateDebouncing = 2,
    kHTPGPortStateProbing    = 3,
    kHTPGPortStateOnline     = 4,
    kHTPGPortStateDetaching  = 5
};

struct HTPGControllerStatus {
    uint32_t abiVersion;
    uint16_t vendorID;
    uint16_t deviceID;
    uint8_t  pciBus;
    uint8_t  pciDevice;
    uint8_t  pciFunction;
    uint8_t  powerState;          // 0 = Off (D3hot), 1 = On (D0)
    uint8_t  alpmEnabled;         // 0 or 1
    uint8_t  devSlpEnabled;       // 0 or 1
    uint8_t  supports64Bit;       // 0 or 1
    uint8_t  supportsNCQ;         // 0 or 1
    uint8_t  aspmEnabled;         // 0 or 1 (config)
    uint8_t  aspmActiveMode;      // 0=Off, 1=L0s, 2=L1, 3=L0s+L1, 0xFF=N/A
    uint8_t  defaultPowerOff;     // 0=Default On, 1=Default Off at boot
    uint8_t  reservedPad;
    uint32_t ahciVersion;
    uint32_t portsImplemented;    // Hardware PI bitmask
    uint32_t enabledPortMask;     // Effective port mask after config
    uint32_t maxSlots;            // Hardware NCS + 1
    uint32_t activeOnlinePorts;   // Bitmask of ports currently online
    char     locationName[64];    // e.g. "SAT0@17"
};

struct HTPGPortStatus {
    uint32_t portIndex;
    uint32_t state;               // HTPGPortStateCode
    uint8_t  implemented;         // Hardware PI bit
    uint8_t  enabled;             // Enabled in effective port mask
    uint8_t  isSSD;               // Non-rotational media
    uint8_t  supportsTRIM;        // DSM TRIM supported
    uint8_t  ncqEnabled;          // NCQ active on this drive
    uint8_t  ncqDepth;            // Effective queue depth
    uint8_t  det;                 // PxSSTS.DET (3 = link established)
    uint8_t  spd;                 // PxSSTS.SPD (1=1.5G, 2=3G, 3=6G)
    uint8_t  ipm;                 // PxSSTS.IPM (1=Active, 2=Partial, 6=Slumber, 8=DevSlp)
    uint8_t  writeCacheEnabled;
    uint16_t reserved;
    uint32_t sectorSize;          // Logical block size (512 or 4096)
    uint64_t sectorCount;         // Total logical blocks
    uint32_t hotPlugCount;        // Hot-add event counter
    uint32_t crcErrorCount;       // PxSERR CRC/link error counter
    char     model[44];
    char     serial[24];
    char     firmware[12];
};

#endif /* HTPGAHCIRegs_hpp */
