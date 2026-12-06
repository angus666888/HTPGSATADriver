// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Angus. All rights reserved.
// Any derivative work or reference must remain open-source under GPLv3 and retain author attribution.
//
//  HTPGAHCIPort.cpp
//  HTPGSATADriver
//

#include "HTPGAHCIPort.hpp"
#include "HTPGSATADriver.hpp"
#include "HTPGBlockStorageDevice.hpp"

#include <IOKit/IOLib.h>
#include <libkern/OSByteOrder.h>
#include <string.h>

#define super OSObject
OSDefineMetaClassAndStructors(HTPGAHCIPort, OSObject)

static constexpr uint32_t kDebounceDelayMs     = 400;
static constexpr uint32_t kProbeTickMs         = 50;
static constexpr uint32_t kProbeMaxTimeoutMs   = 10000; // Supports 2.5" HDD spin-up
static constexpr uint32_t kEngineStopTimeoutMs = 500;

struct HTPGCompletedSlot {
    IODMACommand       *dmaCmd;
    IOStorageCompletion completion;
    uint64_t            byteCount;
    IOReturn            status;
    bool                isSync;
};

#pragma mark - Factory & Lifecycle

HTPGAHCIPort *HTPGAHCIPort::withController(HTPGSATADriver   *controller,
                                           uint32_t          portIndex,
                                           volatile uint8_t *mmioBase,
                                           bool              enabled) {
    HTPGAHCIPort *port = new HTPGAHCIPort;
    if (port && !port->initWithController(controller, portIndex, mmioBase, enabled)) {
        port->release();
        return nullptr;
    }
    return port;
}

bool HTPGAHCIPort::initWithController(HTPGSATADriver   *controller,
                                      uint32_t          portIndex,
                                      volatile uint8_t *mmioBase,
                                      bool              enabled) {
    if (!super::init()) {
        return false;
    }

    fController        = controller;
    fPortIndex         = portIndex;
    fPortMMIO          = mmioBase + AHCI_PORT_BASE(portIndex);
    fEnabled           = enabled;
    fStarted           = false;
    fAlpmEnabled       = controller->isALPMAllowed();
    fDevSlpEnabled     = controller->isDevSlpAllowed();
    fState             = enabled ? kHTPGPortStateEmpty : kHTPGPortStateDisabled;
    fDetaching         = false;

    fSlotLock          = IOSimpleLockAlloc();
    fSyncCmdLock       = IOLockAlloc();
    fActiveMask        = 0;
    memset(fSlots, 0, sizeof(fSlots));

    fCmdListBuf        = nullptr;
    fFisBuf            = nullptr;
    fCmdTablesBuf      = nullptr;
    fAuxDataBuf        = nullptr;
    fCmdList           = nullptr;
    fFisArea           = nullptr;
    fCmdTables         = nullptr;
    fAuxData           = nullptr;
    fCmdListPhys       = 0;
    fFisPhys           = 0;
    fCmdTablesPhys     = 0;
    fAuxDataPhys       = 0;
    memset(fDmaCommands, 0, sizeof(fDmaCommands));

    fDebounceTimer     = nullptr;
    fProbeTimer        = nullptr;
    fProbeElapsedMs    = 0;
    fBlockDevice       = nullptr;

    fSectorSize        = HTPG_SECTOR_SIZE_DEFAULT;
    fSectorCount       = 0;
    fQueueDepth        = 1;
    fNcqEnabled        = false;
    fIsSSD             = false;
    fSupportsTRIM      = false;
    fSupportsDIPM      = false;
    fSupportsDevSlp    = false;
    fSupportsWriteCache = false;
    fWriteCacheEnabled = false;
    memset(fModel, 0, sizeof(fModel));
    memset(fSerial, 0, sizeof(fSerial));
    memset(fFirmware, 0, sizeof(fFirmware));
    memset(fPrevSerial, 0, sizeof(fPrevSerial));

    fHotPlugCount      = 0;
    fCrcErrorCount     = 0;

    if (!fSlotLock || !fSyncCmdLock) {
        return false;
    }

    return true;
}

void HTPGAHCIPort::free() {
    stopPort(true);
    freeDMABuffers();

    if (fSlotLock) {
        IOSimpleLockFree(fSlotLock);
        fSlotLock = nullptr;
    }
    if (fSyncCmdLock) {
        IOLockFree(fSyncCmdLock);
        fSyncCmdLock = nullptr;
    }
    super::free();
}

#pragma mark - DMA Buffer Management

bool HTPGAHCIPort::allocateDMABuffers() {
    const uint64_t physMask = fController->supports64Bit()
        ? 0xFFFFFFFFFFFFF000ULL
        : 0x00000000FFFFF000ULL;
    const IOOptionBits opts = kIODirectionInOut | kIOMemoryPhysicallyContiguous;

    IOByteCount segLen = 0;

    fCmdListBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, opts, 4096, physMask);
    if (!fCmdListBuf) {
        return false;
    }
    fCmdListBuf->prepare();
    fCmdList     = reinterpret_cast<AHCICmdHeader *>(fCmdListBuf->getBytesNoCopy());
    fCmdListPhys = static_cast<uint64_t>(fCmdListBuf->getPhysicalSegment(0, &segLen));
    memset(fCmdList, 0, 4096);

    fFisBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, opts, 4096, physMask);
    if (!fFisBuf) {
        return false;
    }
    fFisBuf->prepare();
    fFisArea = reinterpret_cast<uint8_t *>(fFisBuf->getBytesNoCopy());
    fFisPhys = static_cast<uint64_t>(fFisBuf->getPhysicalSegment(0, &segLen));
    memset(fFisArea, 0, 4096);

    const size_t cmdTablesSize = static_cast<size_t>(HTPG_MAX_CMD_SLOTS) * HTPG_CMD_TBL_STRIDE;
    fCmdTablesBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, opts, cmdTablesSize, physMask);
    if (!fCmdTablesBuf) {
        return false;
    }
    fCmdTablesBuf->prepare();
    fCmdTables     = reinterpret_cast<uint8_t *>(fCmdTablesBuf->getBytesNoCopy());
    fCmdTablesPhys = static_cast<uint64_t>(fCmdTablesBuf->getPhysicalSegment(0, &segLen));
    memset(fCmdTables, 0, cmdTablesSize);

    fAuxDataBuf = IOBufferMemoryDescriptor::inTaskWithPhysicalMask(kernel_task, opts, 4096, physMask);
    if (!fAuxDataBuf) {
        return false;
    }
    fAuxDataBuf->prepare();
    fAuxData     = reinterpret_cast<uint8_t *>(fAuxDataBuf->getBytesNoCopy());
    fAuxDataPhys = static_cast<uint64_t>(fAuxDataBuf->getPhysicalSegment(0, &segLen));
    memset(fAuxData, 0, 4096);

    // Pre-wire Command List headers to their respective Command Tables
    for (uint32_t i = 0; i < HTPG_MAX_CMD_SLOTS; ++i) {
        const uint64_t tblPhys = fCmdTablesPhys + static_cast<uint64_t>(i) * HTPG_CMD_TBL_STRIDE;
        fCmdList[i].ctba  = static_cast<uint32_t>(tblPhys & 0xFFFFFFFFULL);
        fCmdList[i].ctbau = static_cast<uint32_t>(tblPhys >> 32);

        const uint8_t addrBits = fController->supports64Bit() ? 64 : 32;
        fDmaCommands[i] = IODMACommand::withSpecification(
            kIODMACommandOutputHost64,
            addrBits,
            4ULL * 1024ULL * 1024ULL,
            IODMACommand::kMapped,
            0,
            2);
        if (!fDmaCommands[i]) {
            return false;
        }
    }

    return true;
}

void HTPGAHCIPort::freeDMABuffers() {
    for (uint32_t i = 0; i < HTPG_MAX_CMD_SLOTS; ++i) {
        OSSafeReleaseNULL(fDmaCommands[i]);
    }
    if (fAuxDataBuf) {
        fAuxDataBuf->complete();
        OSSafeReleaseNULL(fAuxDataBuf);
    }
    if (fCmdTablesBuf) {
        fCmdTablesBuf->complete();
        OSSafeReleaseNULL(fCmdTablesBuf);
    }
    if (fFisBuf) {
        fFisBuf->complete();
        OSSafeReleaseNULL(fFisBuf);
    }
    if (fCmdListBuf) {
        fCmdListBuf->complete();
        OSSafeReleaseNULL(fCmdListBuf);
    }
    fCmdList   = nullptr;
    fFisArea   = nullptr;
    fCmdTables = nullptr;
    fAuxData   = nullptr;
}

#pragma mark - Port Hardware Control

bool HTPGAHCIPort::startPort() {
    if (!fEnabled) {
        disablePhyHardware();
        fState = kHTPGPortStateDisabled;
        return true;
    }

    if (!fCmdListBuf && !allocateDMABuffers()) {
        IOLog("HTPGSATA[%s]: Port %u failed to allocate DMA buffers\n",
              fController->getLocationName(), fPortIndex);
        return false;
    }

    IOWorkLoop *wl = fController->getControllerWorkLoop();
    if (!fDebounceTimer) {
        fDebounceTimer = IOTimerEventSource::timerEventSource(this, &HTPGAHCIPort::debounceTimerFired);
        if (!fDebounceTimer || wl->addEventSource(fDebounceTimer) != kIOReturnSuccess) {
            return false;
        }
    }
    if (!fProbeTimer) {
        fProbeTimer = IOTimerEventSource::timerEventSource(this, &HTPGAHCIPort::probeTimerFired);
        if (!fProbeTimer || wl->addEventSource(fProbeTimer) != kIOReturnSuccess) {
            return false;
        }
    }

    // Stop engine cleanly before reprogramming DMA base registers
    stopCommandEngine();

    writeReg(AHCI_PxCLB,  static_cast<uint32_t>(fCmdListPhys & 0xFFFFFFFFULL));
    writeReg(AHCI_PxCLBU, static_cast<uint32_t>(fCmdListPhys >> 32));
    writeReg(AHCI_PxFB,   static_cast<uint32_t>(fFisPhys & 0xFFFFFFFFULL));
    writeReg(AHCI_PxFBU,  static_cast<uint32_t>(fFisPhys >> 32));

    // Clear stale error & interrupt status
    writeReg(AHCI_PxSERR, 0xFFFFFFFFU);
    writeReg(AHCI_PxIS,   0xFFFFFFFFU);

    // Configure link power management (HIPM Partial/Slumber) & bring PHY online
    configurePowerManagementRegisters();

    uint32_t cmd = readReg(AHCI_PxCMD);
    cmd |= AHCI_PxCMD_SUD | AHCI_PxCMD_POD | AHCI_PxCMD_FRE;
    writeReg(AHCI_PxCMD, cmd);

    // Enable hot-plug + data + error interrupts (zero polling!)
    writeReg(AHCI_PxIE, AHCI_PxIE_DEFAULT);

    fDetaching = false;
    fStarted   = true;
    fState     = kHTPGPortStateEmpty;

    // Check if a drive is already connected at boot/resume
    const uint32_t det = readReg(AHCI_PxSSTS) & AHCI_SSTS_DET_MASK;
    if (det == AHCI_SSTS_DET_ESTABLISHED) {
        fState = kHTPGPortStateDebouncing;
        fDebounceTimer->setTimeoutMS(50);
    }

    return true;
}

void HTPGAHCIPort::stopPort(bool disablePhy) {
    if (fDebounceTimer) {
        fDebounceTimer->cancelTimeout();
    }
    if (fProbeTimer) {
        fProbeTimer->cancelTimeout();
    }

    if (fStarted) {
        writeReg(AHCI_PxIE, 0);
        detachBlockDevice(false);
        stopCommandEngine();
        if (disablePhy) {
            disablePhyHardware();
        }
        fStarted = false;
    } else if (disablePhy) {
        disablePhyHardware();
    }

    IOWorkLoop *wl = fController ? fController->getControllerWorkLoop() : nullptr;
    if (wl) {
        if (fDebounceTimer) {
            wl->removeEventSource(fDebounceTimer);
            OSSafeReleaseNULL(fDebounceTimer);
        }
        if (fProbeTimer) {
            wl->removeEventSource(fProbeTimer);
            OSSafeReleaseNULL(fProbeTimer);
        }
    }

    fState = (fEnabled && !disablePhy) ? kHTPGPortStateEmpty : kHTPGPortStateDisabled;
}

void HTPGAHCIPort::suspendPort() {
    if (!fStarted) {
        return;
    }

    if (fDebounceTimer) {
        fDebounceTimer->cancelTimeout();
    }
    if (fProbeTimer) {
        fProbeTimer->cancelTimeout();
    }

    // Remember serial number across sleep to detect drive swap during S3
    if (fState == kHTPGPortStateOnline) {
        strlcpy(fPrevSerial, fSerial, sizeof(fPrevSerial));
        flushCache();
        standbyImmediate();
    } else {
        fPrevSerial[0] = '\0';
    }

    writeReg(AHCI_PxIE, 0);
    stopCommandEngine();
}

void HTPGAHCIPort::resumePort() {
    if (!fEnabled) {
        disablePhyHardware();
        return;
    }

    // Reprogram DMA bases (lost across PCI D3hot / S3)
    stopCommandEngine();
    writeReg(AHCI_PxCLB,  static_cast<uint32_t>(fCmdListPhys & 0xFFFFFFFFULL));
    writeReg(AHCI_PxCLBU, static_cast<uint32_t>(fCmdListPhys >> 32));
    writeReg(AHCI_PxFB,   static_cast<uint32_t>(fFisPhys & 0xFFFFFFFFULL));
    writeReg(AHCI_PxFBU,  static_cast<uint32_t>(fFisPhys >> 32));
    writeReg(AHCI_PxSERR, 0xFFFFFFFFU);
    writeReg(AHCI_PxIS,   0xFFFFFFFFU);

    configurePowerManagementRegisters();

    uint32_t cmd = readReg(AHCI_PxCMD);
    cmd |= AHCI_PxCMD_SUD | AHCI_PxCMD_POD | AHCI_PxCMD_FRE;
    writeReg(AHCI_PxCMD, cmd);
    writeReg(AHCI_PxIE, AHCI_PxIE_DEFAULT);

    const uint32_t det = readReg(AHCI_PxSSTS) & AHCI_SSTS_DET_MASK;
    if (fState == kHTPGPortStateOnline) {
        if (det != AHCI_SSTS_DET_ESTABLISHED) {
            // Drive was unplugged during sleep
            detachBlockDevice(true);
            fController->updateIORegistryDiagnostics();
            return;
        }
        // Re-start command engine & verify same drive is still attached
        if (startCommandEngine()) {
            IOReturn idRet = issueSyncCommand(ATA_CMD_IDENTIFY, 0, 0, 0, false, true, 512, 5000);
            if (idRet == kIOReturnSuccess) {
                char resumedSerial[24];
                copyTrimmedATAString(reinterpret_cast<const uint16_t *>(fAuxData) + 10,
                                     10, resumedSerial, sizeof(resumedSerial));
                if (strncmp(resumedSerial, fPrevSerial, sizeof(resumedSerial)) == 0) {
                    configureDriveFeatures();
                    return;
                }
            }
        }
        // Drive was swapped or unresponsive during sleep: cleanly detach and re-probe
        detachBlockDevice(true);
        fState = kHTPGPortStateDebouncing;
        if (fDebounceTimer) {
            fDebounceTimer->setTimeoutMS(kDebounceDelayMs);
        }
    } else if (det == AHCI_SSTS_DET_ESTABLISHED) {
        // Drive was plugged in during sleep
        fState = kHTPGPortStateDebouncing;
        if (fDebounceTimer) {
            fDebounceTimer->setTimeoutMS(kDebounceDelayMs);
        }
    }
}

void HTPGAHCIPort::triggerRescan() {
    if (!fEnabled || !fStarted) {
        return;
    }
    const uint32_t det = readReg(AHCI_PxSSTS) & AHCI_SSTS_DET_MASK;
    if (fState == kHTPGPortStateOnline && det != AHCI_SSTS_DET_ESTABLISHED) {
        detachBlockDevice(true);
        fController->updateIORegistryDiagnostics();
    } else if (fState == kHTPGPortStateEmpty && det == AHCI_SSTS_DET_ESTABLISHED) {
        fState = kHTPGPortStateDebouncing;
        if (fDebounceTimer) {
            fDebounceTimer->setTimeoutMS(100);
        }
    } else if (fState == kHTPGPortStateEmpty) {
        // Force a fresh COMRESET in case PHY was stuck
        performCOMRESET();
        const uint32_t postDet = readReg(AHCI_PxSSTS) & AHCI_SSTS_DET_MASK;
        if (postDet == AHCI_SSTS_DET_ESTABLISHED) {
            fState = kHTPGPortStateDebouncing;
            if (fDebounceTimer) {
                fDebounceTimer->setTimeoutMS(kDebounceDelayMs);
            }
        }
    }
}

void HTPGAHCIPort::requestSafeEject() {
    if (fState != kHTPGPortStateOnline) {
        return;
    }
    flushCache();
    standbyImmediate();
    detachBlockDevice(false);
    fController->updateIORegistryDiagnostics();
}

void HTPGAHCIPort::applyALPMSetting(bool alpmEnabled, bool devSlpEnabled) {
    fAlpmEnabled   = alpmEnabled;
    fDevSlpEnabled = devSlpEnabled;

    if (!fEnabled || !fStarted) {
        return;
    }
    configurePowerManagementRegisters();
    if (fState == kHTPGPortStateOnline) {
        configureDriveFeatures();
    }
}

void HTPGAHCIPort::configurePowerManagementRegisters() {
    uint32_t sctl = readReg(AHCI_PxSCTL);
    sctl &= ~(AHCI_SCTL_DET_MASK | AHCI_SCTL_IPM_MASK);

    uint32_t cmd = readReg(AHCI_PxCMD);
    const uint32_t cap  = fController->getCap();
    const uint32_t cap2 = fController->getCap2();

    if (fAlpmEnabled && (cap & AHCI_CAP_SALP)) {
        // Allow Partial & Slumber transitions (OOB COMINIT wakes PHY on hot-plug)
        sctl |= AHCI_SCTL_IPM_ALL_ALLOWED;
        cmd  |= AHCI_PxCMD_ALPE;
        if (cap & AHCI_CAP_SSC) {
            cmd |= AHCI_PxCMD_ASP; // Prefer Slumber for lower idle power
        } else {
            cmd &= ~AHCI_PxCMD_ASP;
        }
        if (cap2 & AHCI_CAP2_APST) {
            cmd |= AHCI_PxCMD_APSTE;
        }
    } else {
        // Disable Partial & Slumber
        sctl |= AHCI_SCTL_IPM_NONE;
        cmd  &= ~(AHCI_PxCMD_ALPE | AHCI_PxCMD_ASP | AHCI_PxCMD_APSTE);
    }

    writeReg(AHCI_PxSCTL, sctl);
    writeReg(AHCI_PxCMD, cmd);
}

void HTPGAHCIPort::disablePhyHardware() {
    writeReg(AHCI_PxIE, 0);
    stopCommandEngine();

    // Clear SUD, POD, ALPE, ASP, APSTE so PCH SATA PHY releases all power/clock requests
    uint32_t cmd = readReg(AHCI_PxCMD);
    cmd &= ~(AHCI_PxCMD_ST | AHCI_PxCMD_FRE | AHCI_PxCMD_SUD | AHCI_PxCMD_POD |
             AHCI_PxCMD_ALPE | AHCI_PxCMD_ASP | AHCI_PxCMD_APSTE);
    writeReg(AHCI_PxCMD, cmd);

    // Put PHY completely offline (PxSCTL.DET = 4)
    uint32_t sctl = readReg(AHCI_PxSCTL);
    sctl = (sctl & ~AHCI_SCTL_DET_MASK) | AHCI_SCTL_DET_DISABLE;
    writeReg(AHCI_PxSCTL, sctl);
    OSSynchronizeIO();

    writeReg(AHCI_PxSERR, 0xFFFFFFFFU);
    writeReg(AHCI_PxIS,   0xFFFFFFFFU);
    OSSynchronizeIO();
}

bool HTPGAHCIPort::startCommandEngine() {
    // Wait for CR to clear before setting ST
    for (uint32_t i = 0; i < kEngineStopTimeoutMs; ++i) {
        if ((readReg(AHCI_PxCMD) & AHCI_PxCMD_CR) == 0) {
            break;
        }
        IODelay(1000);
    }

    uint32_t cmd = readReg(AHCI_PxCMD);
    cmd |= AHCI_PxCMD_FRE | AHCI_PxCMD_ST;
    writeReg(AHCI_PxCMD, cmd);
    OSSynchronizeIO();
    return true;
}

bool HTPGAHCIPort::stopCommandEngine() {
    uint32_t cmd = readReg(AHCI_PxCMD);
    if ((cmd & (AHCI_PxCMD_ST | AHCI_PxCMD_CR | AHCI_PxCMD_FRE | AHCI_PxCMD_FR)) == 0) {
        return true;
    }

    // Clear ST first, wait for CR == 0
    cmd &= ~AHCI_PxCMD_ST;
    writeReg(AHCI_PxCMD, cmd);
    for (uint32_t i = 0; i < kEngineStopTimeoutMs; ++i) {
        if ((readReg(AHCI_PxCMD) & AHCI_PxCMD_CR) == 0) {
            break;
        }
        IODelay(1000);
    }

    // Clear FRE, wait for FR == 0
    cmd = readReg(AHCI_PxCMD);
    cmd &= ~AHCI_PxCMD_FRE;
    writeReg(AHCI_PxCMD, cmd);
    for (uint32_t i = 0; i < kEngineStopTimeoutMs; ++i) {
        if ((readReg(AHCI_PxCMD) & AHCI_PxCMD_FR) == 0) {
            break;
        }
        IODelay(1000);
    }

    return (readReg(AHCI_PxCMD) & (AHCI_PxCMD_CR | AHCI_PxCMD_FR)) == 0;
}

bool HTPGAHCIPort::performCOMRESET() {
    stopCommandEngine();

    // Assert COMRESET (DET = 1) for 2 ms
    uint32_t sctl = readReg(AHCI_PxSCTL);
    sctl = (sctl & ~AHCI_SCTL_DET_MASK) | AHCI_SCTL_DET_RESET;
    writeReg(AHCI_PxSCTL, sctl);
    OSSynchronizeIO();
    IODelay(2000);

    // De-assert COMRESET (DET = 0)
    sctl &= ~AHCI_SCTL_DET_MASK;
    writeReg(AHCI_PxSCTL, sctl);
    OSSynchronizeIO();

    // Wait up to 20 ms for PHY communication establishment (DET == 3)
    for (uint32_t i = 0; i < 20; ++i) {
        if ((readReg(AHCI_PxSSTS) & AHCI_SSTS_DET_MASK) == AHCI_SSTS_DET_ESTABLISHED) {
            writeReg(AHCI_PxSERR, 0xFFFFFFFFU);
            writeReg(AHCI_PxIS,   0xFFFFFFFFU);
            uint32_t cmd = readReg(AHCI_PxCMD);
            cmd |= AHCI_PxCMD_SUD | AHCI_PxCMD_POD | AHCI_PxCMD_FRE;
            writeReg(AHCI_PxCMD, cmd);
            return true;
        }
        IODelay(1000);
    }

    writeReg(AHCI_PxSERR, 0xFFFFFFFFU);
    return false;
}

#pragma mark - Interrupt Handling (WorkLoop Context)

void HTPGAHCIPort::handlePortInterrupt() {
    const uint32_t pxIS = readReg(AHCI_PxIS);
    if (pxIS == 0) {
        return;
    }

    // Acknowledge interrupts immediately
    writeReg(AHCI_PxIS, pxIS);

    // 1. Fast path: harvest completed I/O slots
    HTPGCompletedSlot completedList[HTPG_MAX_CMD_SLOTS];
    uint32_t completedCount = 0;

    if ((pxIS & (AHCI_PxINT_SDBS | AHCI_PxINT_DHRS | AHCI_PxINT_PSS | AHCI_PxINT_DSS)) != 0) {
        IOSimpleLockLock(fSlotLock);
        if (fActiveMask != 0) {
            const uint32_t hwActive = readReg(AHCI_PxSACT) | readReg(AHCI_PxCI);
            uint32_t doneMask = fActiveMask & ~hwActive;

            while (doneMask != 0) {
                const uint32_t slot = static_cast<uint32_t>(__builtin_ctz(doneMask));
                doneMask &= ~(1U << slot);
                fActiveMask &= ~(1U << slot);

                HTPGSlotContext &ctx = fSlots[slot];
                if (!ctx.inUse) {
                    continue;
                }
                ctx.inUse = false;

                if (ctx.isSync) {
                    ctx.syncStatus = kIOReturnSuccess;
                    ctx.syncDone   = true;
                } else {
                    HTPGCompletedSlot &out = completedList[completedCount++];
                    out.dmaCmd     = fDmaCommands[slot];
                    out.completion = ctx.completion;
                    out.byteCount  = ctx.byteCount;
                    out.status     = kIOReturnSuccess;
                    out.isSync     = false;
                }
            }
        }
        IOSimpleLockUnlock(fSlotLock);
    }

    // Invoke completions outside spinlock
    for (uint32_t i = 0; i < completedCount; ++i) {
        if (completedList[i].dmaCmd) {
            completedList[i].dmaCmd->complete();
            completedList[i].dmaCmd->clearMemoryDescriptor();
        }
        IOStorage::complete(&completedList[i].completion,
                            completedList[i].status,
                            completedList[i].byteCount);
    }

    // 2. Hot-plug & error events
    if ((pxIS & (AHCI_PxINT_HOTPLUG | AHCI_PxINT_FATAL)) != 0) {
        const uint32_t serr = readReg(AHCI_PxSERR);
        if (serr != 0) {
            writeReg(AHCI_PxSERR, serr);
            if ((serr & (AHCI_SERR_DIAG_C | AHCI_SERR_ERR_C)) != 0) {
                fCrcErrorCount++;
            }
        }

        const uint32_t det = readReg(AHCI_PxSSTS) & AHCI_SSTS_DET_MASK;

        if (fController->isDebugLogging()) {
            IOLog("HTPGSATA[%s]: Port %u INT pxIS=0x%08x SERR=0x%08x DET=%u state=%u\n",
                  fController->getLocationName(), fPortIndex, pxIS, serr, det, fState);
        }

        if (fState == kHTPGPortStateOnline) {
            if (det != AHCI_SSTS_DET_ESTABLISHED) {
                // Surprise removal! Immediately abort all in-flight I/O and detach
                IOLog("HTPGSATA[%s]: Port %u hot-unplug detected (DET=%u)\n",
                      fController->getLocationName(), fPortIndex, det);
                detachBlockDevice(true);
                fController->updateIORegistryDiagnostics();
            } else if ((pxIS & AHCI_PxINT_FATAL) != 0) {
                // Transient media/interface error while drive is still connected
                IOLog("HTPGSATA[%s]: Port %u fatal error pxIS=0x%08x TFD=0x%08x, recovering\n",
                      fController->getLocationName(), fPortIndex, pxIS, readReg(AHCI_PxTFD));
                resetPortAfterError();
            }
        } else if (fState == kHTPGPortStateEmpty || fState == kHTPGPortStateDebouncing) {
            if ((pxIS & AHCI_PxINT_HOTPLUG) != 0) {
                // Debounce physical contact bounce before probing
                fState = kHTPGPortStateDebouncing;
                if (fDebounceTimer) {
                    fDebounceTimer->cancelTimeout();
                    fDebounceTimer->setTimeoutMS(kDebounceDelayMs);
                }
            }
        }
    }
}

#pragma mark - Hot-Plug Debounce, Probe & Teardown

void HTPGAHCIPort::debounceTimerFired(OSObject *owner, IOTimerEventSource *sender) {
    HTPGAHCIPort *self = OSDynamicCast(HTPGAHCIPort, owner);
    if (self) {
        self->handleDebounceTimeout();
    }
}

void HTPGAHCIPort::probeTimerFired(OSObject *owner, IOTimerEventSource *sender) {
    HTPGAHCIPort *self = OSDynamicCast(HTPGAHCIPort, owner);
    if (self) {
        self->handleProbeStep();
    }
}

void HTPGAHCIPort::handleDebounceTimeout() {
    if (!fEnabled || !fStarted || fState == kHTPGPortStateOnline) {
        return;
    }

    const uint32_t det = readReg(AHCI_PxSSTS) & AHCI_SSTS_DET_MASK;
    if (det != AHCI_SSTS_DET_ESTABLISHED) {
        // False trigger or drive unplugged during debounce
        fState = kHTPGPortStateEmpty;
        writeReg(AHCI_PxSERR, 0xFFFFFFFFU);
        return;
    }

    // Perform clean COMRESET and start asynchronous BSY/DRQ wait (handles 2.5" HDD spin-up)
    if (!performCOMRESET()) {
        fState = kHTPGPortStateEmpty;
        return;
    }

    fState          = kHTPGPortStateProbing;
    fProbeElapsedMs = 0;
    if (fProbeTimer) {
        fProbeTimer->setTimeoutMS(kProbeTickMs);
    }
}

void HTPGAHCIPort::handleProbeStep() {
    if (fState != kHTPGPortStateProbing) {
        return;
    }

    const uint32_t det = readReg(AHCI_PxSSTS) & AHCI_SSTS_DET_MASK;
    if (det != AHCI_SSTS_DET_ESTABLISHED) {
        fState = kHTPGPortStateEmpty;
        return;
    }

    const uint32_t tfd = readReg(AHCI_PxTFD);
    if ((tfd & (AHCI_PxTFD_BSY | AHCI_PxTFD_DRQ)) == 0) {
        completeOnlineProbe();
        return;
    }

    fProbeElapsedMs += kProbeTickMs;
    if (fProbeElapsedMs >= kProbeMaxTimeoutMs) {
        IOLog("HTPGSATA[%s]: Port %u probe timed out waiting for BSY/DRQ (TFD=0x%08x)\n",
              fController->getLocationName(), fPortIndex, tfd);
        fState = kHTPGPortStateEmpty;
        return;
    }

    if (fProbeTimer) {
        fProbeTimer->setTimeoutMS(kProbeTickMs);
    }
}

void HTPGAHCIPort::completeOnlineProbe() {
    const uint32_t sig = readReg(AHCI_PxSIG);
    if (sig != AHCI_SIG_ATA) {
        IOLog("HTPGSATA[%s]: Port %u non-ATA device signature 0x%08x ignored\n",
              fController->getLocationName(), fPortIndex, sig);
        fState = kHTPGPortStateEmpty;
        return;
    }

    if (!startCommandEngine()) {
        fState = kHTPGPortStateEmpty;
        return;
    }

    // Clear errors before IDENTIFY
    writeReg(AHCI_PxSERR, 0xFFFFFFFFU);
    writeReg(AHCI_PxIS,   0xFFFFFFFFU);

    IOReturn ret = issueSyncCommand(ATA_CMD_IDENTIFY, 0, 0, 0, false, true, 512, 5000);
    if (ret != kIOReturnSuccess) {
        IOLog("HTPGSATA[%s]: Port %u IDENTIFY DEVICE failed (0x%x)\n",
              fController->getLocationName(), fPortIndex, ret);
        stopCommandEngine();
        fState = kHTPGPortStateEmpty;
        return;
    }

    if (!parseIdentifyData(reinterpret_cast<const uint16_t *>(fAuxData))) {
        IOLog("HTPGSATA[%s]: Port %u invalid IDENTIFY geometry\n",
              fController->getLocationName(), fPortIndex);
        stopCommandEngine();
        fState = kHTPGPortStateEmpty;
        return;
    }

    configureDriveFeatures();

    fDetaching = false;
    fState     = kHTPGPortStateOnline;
    fHotPlugCount++;

    const uint32_t spd = (readReg(AHCI_PxSSTS) & AHCI_SSTS_SPD_MASK) >> AHCI_SSTS_SPD_SHIFT;
    IOLog("HTPGSATA[%s]: Port %u ONLINE - \"%s\" (SN:%s, %llu MB, Gen%u, NCQ=%s/%u, %s, TRIM=%s)\n",
          fController->getLocationName(),
          fPortIndex,
          fModel,
          fSerial,
          (fSectorCount * fSectorSize) / (1024ULL * 1024ULL),
          spd,
          fNcqEnabled ? "Yes" : "No",
          fQueueDepth,
          fIsSSD ? "SSD" : "HDD",
          fSupportsTRIM ? "Yes" : "No");

    // Publish IOBlockStorageDevice nub to macOS storage stack
    HTPGBlockStorageDevice *dev = HTPGBlockStorageDevice::withPort(this);
    if (dev) {
        if (dev->attach(fController)) {
            fBlockDevice = dev;
            dev->publishStorageProperties();
            dev->registerService();
        } else {
            dev->release();
        }
    }

    fController->updateIORegistryDiagnostics();
}

void HTPGAHCIPort::detachBlockDevice(bool surpriseRemoval) {
    IOSimpleLockLock(fSlotLock);
    fDetaching = true;
    IOSimpleLockUnlock(fSlotLock);

    fState = kHTPGPortStateDetaching;

    if (fProbeTimer) {
        fProbeTimer->cancelTimeout();
    }

    // Stop command list immediately so hardware touches no more DMA buffers
    stopCommandEngine();

    // Abort every in-flight I/O with kIOReturnNotAttached so APFS never hangs
    abortAllInFlight(surpriseRemoval ? kIOReturnNotAttached : kIOReturnAborted);

    if (fBlockDevice) {
        HTPGBlockStorageDevice *dev = fBlockDevice;
        fBlockDevice = nullptr;
        dev->markDetached();
        dev->terminate(kIOServiceRequired | kIOServiceSynchronous);
        dev->release();
    }

    // Clear drive metadata
    fSectorCount = 0;
    fModel[0]    = '\0';
    fSerial[0]   = '\0';
    fFirmware[0] = '\0';

    // Re-arm port for next hot-plug insertion
    writeReg(AHCI_PxSERR, 0xFFFFFFFFU);
    writeReg(AHCI_PxIS,   0xFFFFFFFFU);
    if (fEnabled && fStarted) {
        configurePowerManagementRegisters();
        uint32_t cmd = readReg(AHCI_PxCMD);
        cmd |= AHCI_PxCMD_SUD | AHCI_PxCMD_POD | AHCI_PxCMD_FRE;
        writeReg(AHCI_PxCMD, cmd);
        writeReg(AHCI_PxIE, AHCI_PxIE_DEFAULT);
    }

    IOSimpleLockLock(fSlotLock);
    fDetaching = false;
    IOSimpleLockUnlock(fSlotLock);

    fState = fEnabled ? kHTPGPortStateEmpty : kHTPGPortStateDisabled;
}

void HTPGAHCIPort::abortAllInFlight(IOReturn abortStatus) {
    HTPGCompletedSlot abortedList[HTPG_MAX_CMD_SLOTS];
    uint32_t abortedCount = 0;

    IOSimpleLockLock(fSlotLock);
    uint32_t mask = fActiveMask;
    fActiveMask = 0;
    while (mask != 0) {
        const uint32_t slot = static_cast<uint32_t>(__builtin_ctz(mask));
        mask &= ~(1U << slot);

        HTPGSlotContext &ctx = fSlots[slot];
        if (!ctx.inUse) {
            continue;
        }
        ctx.inUse = false;

        if (ctx.isSync) {
            ctx.syncStatus = abortStatus;
            ctx.syncDone   = true;
        } else {
            HTPGCompletedSlot &out = abortedList[abortedCount++];
            out.dmaCmd     = fDmaCommands[slot];
            out.completion = ctx.completion;
            out.byteCount  = 0;
            out.status     = abortStatus;
            out.isSync     = false;
        }
    }
    IOSimpleLockUnlock(fSlotLock);

    for (uint32_t i = 0; i < abortedCount; ++i) {
        if (abortedList[i].dmaCmd) {
            abortedList[i].dmaCmd->complete();
            abortedList[i].dmaCmd->clearMemoryDescriptor();
        }
        IOStorage::complete(&abortedList[i].completion, abortStatus, 0);
    }
}

void HTPGAHCIPort::resetPortAfterError() {
    stopCommandEngine();
    abortAllInFlight(kIOReturnIOError);

    writeReg(AHCI_PxSERR, 0xFFFFFFFFU);
    writeReg(AHCI_PxIS,   0xFFFFFFFFU);

    // Issue COMRESET if BSY/DRQ is wedged
    if ((readReg(AHCI_PxTFD) & (AHCI_PxTFD_BSY | AHCI_PxTFD_DRQ)) != 0) {
        performCOMRESET();
    }
    startCommandEngine();
}

#pragma mark - IDENTIFY & ATA Feature Configuration

void HTPGAHCIPort::copyTrimmedATAString(const uint16_t *words,
                                        size_t          wordCount,
                                        char           *dst,
                                        size_t          dstSize) {
    size_t pos = 0;
    for (size_t i = 0; i < wordCount && (pos + 2) < dstSize; ++i) {
        const uint16_t w = words[i];
        dst[pos++] = static_cast<char>((w >> 8) & 0xFF);
        dst[pos++] = static_cast<char>(w & 0xFF);
    }
    dst[pos] = '\0';

    // Trim trailing spaces
    while (pos > 0 && (dst[pos - 1] == ' ' || dst[pos - 1] == '\0')) {
        dst[--pos] = '\0';
    }
    // Trim leading spaces
    size_t lead = 0;
    while (dst[lead] == ' ') {
        lead++;
    }
    if (lead > 0) {
        memmove(dst, dst + lead, pos - lead + 1);
    }
}

bool HTPGAHCIPort::parseIdentifyData(const uint16_t *idWords) {
    copyTrimmedATAString(idWords + 27, 20, fModel,    sizeof(fModel));
    copyTrimmedATAString(idWords + 10, 10, fSerial,   sizeof(fSerial));
    copyTrimmedATAString(idWords + 23,  4, fFirmware, sizeof(fFirmware));

    // LBA48 vs LBA28 capacity
    if ((idWords[83] & (1U << 10)) != 0) {
        fSectorCount = static_cast<uint64_t>(idWords[100]) |
                       (static_cast<uint64_t>(idWords[101]) << 16) |
                       (static_cast<uint64_t>(idWords[102]) << 32) |
                       (static_cast<uint64_t>(idWords[103]) << 48);
    } else {
        fSectorCount = static_cast<uint64_t>(idWords[60]) |
                       (static_cast<uint64_t>(idWords[61]) << 16);
    }

    if (fSectorCount == 0) {
        return false;
    }

    // Logical sector size (Word 106 bit 14==1, bit 15==0, bit 12==1 -> Words 117..118 in words)
    fSectorSize = HTPG_SECTOR_SIZE_DEFAULT;
    if ((idWords[106] & 0xC000U) == 0x4000U && (idWords[106] & (1U << 12)) != 0) {
        const uint32_t wordsPerSector = static_cast<uint32_t>(idWords[117]) |
                                        (static_cast<uint32_t>(idWords[118]) << 16);
        if (wordsPerSector >= 256 && wordsPerSector <= 2048) {
            fSectorSize = wordsPerSector * 2U;
        }
    }

    // NCQ capability & depth
    const bool driveNCQ = (idWords[76] & (1U << 8)) != 0;
    const uint32_t driveDepth = static_cast<uint32_t>(idWords[75] & 0x1FU) + 1U;
    const uint32_t ctrlDepth  = fController->getMaxSlots();

    fNcqEnabled = driveNCQ && fController->supportsNCQ() && (driveDepth > 1) && (ctrlDepth > 1);
    fQueueDepth = fNcqEnabled ? (driveDepth < ctrlDepth ? driveDepth : ctrlDepth) : 1U;
    if (fQueueDepth > HTPG_MAX_CMD_SLOTS) {
        fQueueDepth = HTPG_MAX_CMD_SLOTS;
    }

    // Media type & features
    fIsSSD              = (idWords[217] == 0x0001U);
    fSupportsTRIM       = (idWords[169] & 0x0001U) != 0;
    fSupportsDIPM       = (idWords[76] & (1U << 9)) != 0;
    fSupportsDevSlp     = (idWords[78] & (1U << 8)) != 0;
    fSupportsWriteCache = (idWords[82] & (1U << 5)) != 0;
    fWriteCacheEnabled  = (idWords[85] & (1U << 5)) != 0;

    return true;
}

void HTPGAHCIPort::configureDriveFeatures() {
    // Enable write cache if supported
    if (fSupportsWriteCache && !fWriteCacheEnabled) {
        if (issueSyncCommand(ATA_CMD_SET_FEATURES, ATA_FEAT_ENABLE_WCACHE, 0, 0, false, false, 0, 2000) == kIOReturnSuccess) {
            fWriteCacheEnabled = true;
        }
    }

    // Enable or disable DIPM (Device-Initiated Power Management) to match ALPM policy
    if (fSupportsDIPM) {
        const uint8_t sub = fAlpmEnabled ? ATA_FEAT_ENABLE_SATA_FEAT : ATA_FEAT_DISABLE_SATA_FEAT;
        issueSyncCommand(ATA_CMD_SET_FEATURES, sub, ATA_SATA_FEAT_DIPM, 0, false, false, 0, 2000);
    }

    // Enable DevSlp if both controller and drive support it
    const uint32_t cap2 = fController->getCap2();
    if (fSupportsDevSlp && (cap2 & AHCI_CAP2_SDS)) {
        const bool wantDevSlp = fAlpmEnabled && fDevSlpEnabled;
        const uint8_t sub = wantDevSlp ? ATA_FEAT_ENABLE_SATA_FEAT : ATA_FEAT_DISABLE_SATA_FEAT;
        if (issueSyncCommand(ATA_CMD_SET_FEATURES, sub, ATA_SATA_FEAT_DEVSLP, 0, false, false, 0, 2000) == kIOReturnSuccess) {
            uint32_t devslp = readReg(AHCI_PxDEVSLP);
            if ((devslp & AHCI_DEVSLP_DSP) != 0) {
                if (wantDevSlp && (cap2 & AHCI_CAP2_SADM)) {
                    devslp |= AHCI_DEVSLP_ADSE;
                } else {
                    devslp &= ~AHCI_DEVSLP_ADSE;
                }
                writeReg(AHCI_PxDEVSLP, devslp);
            }
        }
    }
}

#pragma mark - Synchronous Internal Commands

IOReturn HTPGAHCIPort::issueSyncCommand(uint8_t  ataCmd,
                                        uint8_t  feature,
                                        uint8_t  count,
                                        uint64_t lba,
                                        bool     isWrite,
                                        bool     hasData,
                                        uint32_t dataLen,
                                        uint32_t timeoutMs) {
    IOLockLock(fSyncCmdLock);

    const bool onWorkLoop = fController->getControllerWorkLoop()->inGate();

    // Wait for any in-flight NCQ commands to drain before issuing a non-NCQ command
    for (uint32_t waited = 0; waited < 3000; ++waited) {
        IOSimpleLockLock(fSlotLock);
        const bool idle = (fActiveMask == 0);
        const bool detaching = fDetaching;
        if (idle && !detaching) {
            // Claim slot 0
            fActiveMask |= 1U;
            HTPGSlotContext &ctx = fSlots[0];
            ctx.inUse      = true;
            ctx.isNCQ      = false;
            ctx.isSync     = true;
            ctx.syncDone   = false;
            ctx.syncStatus = kIOReturnSuccess;
            ctx.byteCount  = dataLen;
            IOSimpleLockUnlock(fSlotLock);
            goto slotAcquired;
        }
        IOSimpleLockUnlock(fSlotLock);

        if (detaching) {
            IOLockUnlock(fSyncCmdLock);
            return kIOReturnNotAttached;
        }
        if (onWorkLoop) {
            IODelay(1000);
        } else {
            IOSleep(1);
        }
    }

    IOLockUnlock(fSyncCmdLock);
    return kIOReturnTimeout;

slotAcquired:
    AHCICmdTable *tbl = reinterpret_cast<AHCICmdTable *>(fCmdTables);
    memset(tbl->cfis, 0, sizeof(tbl->cfis));

    AHCIFisRegH2D *fis = reinterpret_cast<AHCIFisRegH2D *>(tbl->cfis);
    fis->fisType    = FIS_TYPE_REG_H2D;
    fis->pmPortAndC = 0x80; // Command FIS
    fis->command    = ataCmd;
    fis->featureLo  = feature;
    fis->lba0       = static_cast<uint8_t>(lba & 0xFFU);
    fis->lba1       = static_cast<uint8_t>((lba >> 8) & 0xFFU);
    fis->lba2       = static_cast<uint8_t>((lba >> 16) & 0xFFU);
    fis->device     = 0x40;
    fis->lba3       = static_cast<uint8_t>((lba >> 24) & 0xFFU);
    fis->lba4       = static_cast<uint8_t>((lba >> 32) & 0xFFU);
    fis->lba5       = static_cast<uint8_t>((lba >> 40) & 0xFFU);
    fis->countLo    = count;

    AHCICmdHeader &hdr = fCmdList[0];
    hdr.flags = static_cast<uint16_t>(AHCI_CMDH_CFL_H2D | (isWrite ? AHCI_CMDH_WRITE : 0));
    hdr.prdbc = 0;

    if (hasData && dataLen > 0) {
        hdr.prdtl = 1;
        tbl->prdt[0].dba      = static_cast<uint32_t>(fAuxDataPhys & 0xFFFFFFFFULL);
        tbl->prdt[0].dbau     = static_cast<uint32_t>(fAuxDataPhys >> 32);
        tbl->prdt[0].reserved = 0;
        tbl->prdt[0].dbcAndI  = ((dataLen - 1U) & 0x003FFFFFU) | 0x80000000U;
    } else {
        hdr.prdtl = 0;
    }

    OSSynchronizeIO();
    writeReg(AHCI_PxCI, 1U);

    IOReturn result = kIOReturnTimeout;

    for (uint32_t waited = 0; waited < timeoutMs; ++waited) {
        if (fDetaching) {
            result = kIOReturnNotAttached;
            break;
        }

        if (onWorkLoop) {
            const uint32_t pxIS = readReg(AHCI_PxIS);
            if ((pxIS & AHCI_PxINT_FATAL) != 0) {
                writeReg(AHCI_PxIS, pxIS);
                result = kIOReturnIOError;
                break;
            }
            if ((readReg(AHCI_PxCI) & 1U) == 0) {
                writeReg(AHCI_PxIS, pxIS & (AHCI_PxINT_DHRS | AHCI_PxINT_PSS | AHCI_PxINT_DSS | AHCI_PxINT_SDBS));
                const uint32_t tfd = readReg(AHCI_PxTFD);
                result = ((tfd & AHCI_PxTFD_ERR) != 0) ? kIOReturnIOError : kIOReturnSuccess;
                break;
            }
            IODelay(1000);
        } else {
            if (fSlots[0].syncDone) {
                result = fSlots[0].syncStatus;
                break;
            }
            if ((readReg(AHCI_PxCI) & 1U) == 0) {
                const uint32_t tfd = readReg(AHCI_PxTFD);
                result = ((tfd & AHCI_PxTFD_ERR) != 0) ? kIOReturnIOError : kIOReturnSuccess;
                break;
            }
            IOSleep(1);
        }
    }

    IOSimpleLockLock(fSlotLock);
    fActiveMask &= ~1U;
    fSlots[0].inUse  = false;
    fSlots[0].isSync = false;
    IOSimpleLockUnlock(fSlotLock);

    IOLockUnlock(fSyncCmdLock);
    return result;
}

#pragma mark - High-Performance Async NCQ Data Path

IOReturn HTPGAHCIPort::submitAsyncReadWrite(IOMemoryDescriptor  *buffer,
                                            UInt64               block,
                                            UInt64               nblks,
                                            IOStorageAttributes *attributes,
                                            IOStorageCompletion *completion) {
    if (!buffer || nblks == 0) {
        IOStorage::complete(completion, kIOReturnBadArgument, 0);
        return kIOReturnSuccess;
    }

    if (fDetaching || fState != kHTPGPortStateOnline) {
        IOStorage::complete(completion, kIOReturnNotAttached, 0);
        return kIOReturnSuccess;
    }

    if (block >= fSectorCount || nblks > (fSectorCount - block) || nblks > 0xFFFFU) {
        IOStorage::complete(completion, kIOReturnBadArgument, 0);
        return kIOReturnSuccess;
    }

    const bool isWrite = (buffer->getDirection() == kIODirectionOut);
    const uint64_t byteCount = nblks * static_cast<uint64_t>(fSectorSize);

    // 1. Allocate a free hardware command slot (up to fQueueDepth)
    uint32_t slot = HTPG_MAX_CMD_SLOTS;
    const uint32_t depthMask = (fQueueDepth >= 32) ? 0xFFFFFFFFU : ((1U << fQueueDepth) - 1U);

    for (uint32_t attempt = 0; attempt < 2000; ++attempt) {
        IOSimpleLockLock(fSlotLock);
        if (fDetaching || fState != kHTPGPortStateOnline) {
            IOSimpleLockUnlock(fSlotLock);
            IOStorage::complete(completion, kIOReturnNotAttached, 0);
            return kIOReturnSuccess;
        }
        const uint32_t freeMask = depthMask & ~fActiveMask;
        if (freeMask != 0) {
            slot = static_cast<uint32_t>(__builtin_ctz(freeMask));
            fActiveMask |= (1U << slot);
            HTPGSlotContext &ctx = fSlots[slot];
            ctx.inUse      = true;
            ctx.isNCQ      = fNcqEnabled;
            ctx.isSync     = false;
            ctx.syncDone   = false;
            ctx.byteCount  = byteCount;
            if (completion) {
                ctx.completion = *completion;
            } else {
                memset(&ctx.completion, 0, sizeof(ctx.completion));
            }
            IOSimpleLockUnlock(fSlotLock);
            break;
        }
        IOSimpleLockUnlock(fSlotLock);
        IOSleep(1);
    }

    if (slot >= HTPG_MAX_CMD_SLOTS) {
        IOStorage::complete(completion, kIOReturnBusy, 0);
        return kIOReturnSuccess;
    }

    // 2. Map scatter-gather physical segments outside spinlock (zero-copy 64-bit DMA)
    IODMACommand *dmaCmd = fDmaCommands[slot];
    IOReturn prepRet = dmaCmd->setMemoryDescriptor(buffer, false);
    if (prepRet == kIOReturnSuccess) {
        prepRet = dmaCmd->prepare(0, byteCount);
    }
    if (prepRet != kIOReturnSuccess) {
        dmaCmd->clearMemoryDescriptor();
        IOSimpleLockLock(fSlotLock);
        fActiveMask &= ~(1U << slot);
        fSlots[slot].inUse = false;
        IOSimpleLockUnlock(fSlotLock);
        IOStorage::complete(completion, prepRet, 0);
        return kIOReturnSuccess;
    }

    IODMACommand::Segment64 segs[HTPG_MAX_PRDT_ENTRIES];
    UInt64 offset = 0;
    UInt32 numSegs = HTPG_MAX_PRDT_ENTRIES;
    IOReturn segRet = dmaCmd->gen64IOVMSegments(&offset, segs, &numSegs);
    if (segRet != kIOReturnSuccess || numSegs == 0 || offset < byteCount) {
        dmaCmd->complete();
        dmaCmd->clearMemoryDescriptor();
        IOSimpleLockLock(fSlotLock);
        fActiveMask &= ~(1U << slot);
        fSlots[slot].inUse = false;
        IOSimpleLockUnlock(fSlotLock);
        IOStorage::complete(completion, kIOReturnNoMemory, 0);
        return kIOReturnSuccess;
    }

    // 3. Populate Command Table & FIS
    AHCICmdTable *tbl = reinterpret_cast<AHCICmdTable *>(
        fCmdTables + static_cast<size_t>(slot) * HTPG_CMD_TBL_STRIDE);

    for (UInt32 i = 0; i < numSegs; ++i) {
        tbl->prdt[i].dba      = static_cast<uint32_t>(segs[i].fIOVMAddr & 0xFFFFFFFFULL);
        tbl->prdt[i].dbau     = static_cast<uint32_t>(segs[i].fIOVMAddr >> 32);
        tbl->prdt[i].reserved = 0;
        uint32_t dbc = static_cast<uint32_t>(segs[i].fLength - 1ULL) & 0x003FFFFFU;
        if (i + 1 == numSegs) {
            dbc |= 0x80000000U; // Interrupt on completion of last PRD
        }
        tbl->prdt[i].dbcAndI = dbc;
    }

    memset(tbl->cfis, 0, sizeof(AHCIFisRegH2D));
    AHCIFisRegH2D *fis = reinterpret_cast<AHCIFisRegH2D *>(tbl->cfis);
    fis->fisType    = FIS_TYPE_REG_H2D;
    fis->pmPortAndC = 0x80;
    fis->lba0       = static_cast<uint8_t>(block & 0xFFU);
    fis->lba1       = static_cast<uint8_t>((block >> 8) & 0xFFU);
    fis->lba2       = static_cast<uint8_t>((block >> 16) & 0xFFU);
    fis->lba3       = static_cast<uint8_t>((block >> 24) & 0xFFU);
    fis->lba4       = static_cast<uint8_t>((block >> 32) & 0xFFU);
    fis->lba5       = static_cast<uint8_t>((block >> 40) & 0xFFU);
    fis->device     = 0x40;

    if (fNcqEnabled) {
        fis->command   = isWrite ? ATA_CMD_WRITE_FPDMA_QUEUED : ATA_CMD_READ_FPDMA_QUEUED;
        fis->featureLo = static_cast<uint8_t>(nblks & 0xFFU);
        fis->featureHi = static_cast<uint8_t>((nblks >> 8) & 0xFFU);
        fis->countLo   = static_cast<uint8_t>(slot << 3); // NCQ Tag in [7:3]
        if (attributes && (attributes->options & kIOStorageOptionForceUnitAccess) != 0) {
            fis->device |= 0x80; // FUA
        }
    } else {
        fis->command = isWrite ? ATA_CMD_WRITE_DMA_EXT : ATA_CMD_READ_DMA_EXT;
        fis->countLo = static_cast<uint8_t>(nblks & 0xFFU);
        fis->countHi = static_cast<uint8_t>((nblks >> 8) & 0xFFU);
    }

    AHCICmdHeader &hdr = fCmdList[slot];
    hdr.flags = static_cast<uint16_t>(AHCI_CMDH_CFL_H2D | (isWrite ? AHCI_CMDH_WRITE : 0));
    hdr.prdtl = static_cast<uint16_t>(numSegs);
    hdr.prdbc = 0;

    // 4. Commit to hardware under spinlock
    IOSimpleLockLock(fSlotLock);
    if (fDetaching || fState != kHTPGPortStateOnline) {
        fActiveMask &= ~(1U << slot);
        fSlots[slot].inUse = false;
        IOSimpleLockUnlock(fSlotLock);
        dmaCmd->complete();
        dmaCmd->clearMemoryDescriptor();
        IOStorage::complete(completion, kIOReturnNotAttached, 0);
        return kIOReturnSuccess;
    }

    OSSynchronizeIO();
    const uint32_t bit = 1U << slot;
    if (fNcqEnabled) {
        writeReg(AHCI_PxSACT, bit); // Must precede PxCI per AHCI 1.3.1
    }
    writeReg(AHCI_PxCI, bit);
    IOSimpleLockUnlock(fSlotLock);

    return kIOReturnSuccess;
}

IOReturn HTPGAHCIPort::flushCache() {
    if (fDetaching || fState != kHTPGPortStateOnline) {
        return kIOReturnNotAttached;
    }
    return issueSyncCommand(ATA_CMD_FLUSH_CACHE_EXT, 0, 0, 0, false, false, 0, 10000);
}

IOReturn HTPGAHCIPort::setWriteCache(bool enable) {
    if (fDetaching || fState != kHTPGPortStateOnline) {
        return kIOReturnNotAttached;
    }
    if (!fSupportsWriteCache) {
        return kIOReturnUnsupported;
    }
    const uint8_t feat = enable ? ATA_FEAT_ENABLE_WCACHE : ATA_FEAT_DISABLE_WCACHE;
    IOReturn ret = issueSyncCommand(ATA_CMD_SET_FEATURES, feat, 0, 0, false, false, 0, 2000);
    if (ret == kIOReturnSuccess) {
        fWriteCacheEnabled = enable;
    }
    return ret;
}

IOReturn HTPGAHCIPort::standbyImmediate() {
    if (fDetaching || fState != kHTPGPortStateOnline) {
        return kIOReturnNotAttached;
    }
    return issueSyncCommand(ATA_CMD_STANDBY_IMMEDIATE, 0, 0, 0, false, false, 0, 5000);
}

IOReturn HTPGAHCIPort::unmapExtents(IOBlockStorageDeviceExtent *extents, UInt32 extentsCount) {
    if (fDetaching || fState != kHTPGPortStateOnline) {
        return kIOReturnNotAttached;
    }
    if (!fSupportsTRIM || !extents || extentsCount == 0) {
        return kIOReturnUnsupported;
    }

    // Batch TRIM ranges into 512-byte DSM blocks (up to 64 8-byte ranges per block)
    uint64_t *entries = reinterpret_cast<uint64_t *>(fAuxData);
    uint32_t entryIdx = 0;

    for (UInt32 i = 0; i < extentsCount; ++i) {
        uint64_t lba = extents[i].blockStart;
        uint64_t rem = extents[i].blockCount;

        while (rem > 0) {
            if (entryIdx == 0) {
                memset(fAuxData, 0, 512);
            }
            const uint64_t chunk = (rem > 0xFFFFULL) ? 0xFFFFULL : rem;
            const uint64_t rangeEntry = (lba & 0x0000FFFFFFFFFFFFULL) | (chunk << 48);
            entries[entryIdx++] = OSSwapHostToLittleInt64(rangeEntry);
            lba += chunk;
            rem -= chunk;

            if (entryIdx == 64) {
                IOReturn ret = issueSyncCommand(ATA_CMD_DSM, 0x01, 1, 0, true, true, 512, 10000);
                if (ret != kIOReturnSuccess) {
                    return ret;
                }
                entryIdx = 0;
            }
        }
    }

    if (entryIdx > 0) {
        return issueSyncCommand(ATA_CMD_DSM, 0x01, 1, 0, true, true, 512, 10000);
    }

    return kIOReturnSuccess;
}

#pragma mark - Status & Telemetry

void HTPGAHCIPort::fillPortStatus(HTPGPortStatus *outStatus) const {
    if (!outStatus) {
        return;
    }
    memset(outStatus, 0, sizeof(*outStatus));
    outStatus->portIndex         = fPortIndex;
    outStatus->state             = fState;
    outStatus->implemented       = 1;
    outStatus->enabled           = fEnabled ? 1 : 0;
    outStatus->isSSD             = fIsSSD ? 1 : 0;
    outStatus->supportsTRIM      = fSupportsTRIM ? 1 : 0;
    outStatus->ncqEnabled        = fNcqEnabled ? 1 : 0;
    outStatus->ncqDepth          = static_cast<uint8_t>(fQueueDepth);
    outStatus->writeCacheEnabled = fWriteCacheEnabled ? 1 : 0;
    outStatus->sectorSize        = fSectorSize;
    outStatus->sectorCount       = fSectorCount;
    outStatus->hotPlugCount      = fHotPlugCount;
    outStatus->crcErrorCount     = fCrcErrorCount;

    if (fStarted && fPortMMIO) {
        const uint32_t ssts = readReg(AHCI_PxSSTS);
        outStatus->det = static_cast<uint8_t>(ssts & AHCI_SSTS_DET_MASK);
        outStatus->spd = static_cast<uint8_t>((ssts & AHCI_SSTS_SPD_MASK) >> AHCI_SSTS_SPD_SHIFT);
        outStatus->ipm = static_cast<uint8_t>((ssts & AHCI_SSTS_IPM_MASK) >> AHCI_SSTS_IPM_SHIFT);
    }

    strlcpy(outStatus->model,    fModel,    sizeof(outStatus->model));
    strlcpy(outStatus->serial,   fSerial,   sizeof(outStatus->serial));
    strlcpy(outStatus->firmware, fFirmware, sizeof(outStatus->firmware));
}
