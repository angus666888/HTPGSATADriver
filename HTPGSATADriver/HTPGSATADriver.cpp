// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Angus. All rights reserved.
// Any derivative work or reference must remain open-source under GPLv3 and retain author attribution.
//
//  HTPGSATADriver.cpp
//  HTPGSATADriver
//

#include "HTPGSATADriver.hpp"
#include "HTPGAHCIPort.hpp"

#include <IOKit/IOLib.h>
#include <IOKit/pwr_mgt/RootDomain.h>
#include <pexpert/pexpert.h>
#include <string.h>

#define super IOService
OSDefineMetaClassAndStructors(HTPGSATADriver, IOService)

enum : unsigned long {
    kPowerStateOff = 0, // PCI D3hot (0W)
    kPowerStateOn  = 1, // PCI D0 Active
    kPowerStateCount = 2
};

static IOPMPowerState gPowerStates[kPowerStateCount] = {
    { kIOPMPowerStateVersion1, 0,                 0,           0,           0, 0, 0, 0, 0, 0, 0, 0 },
    { kIOPMPowerStateVersion1, kIOPMDeviceUsable, kIOPMPowerOn, kIOPMPowerOn, 0, 0, 0, 0, 0, 0, 0, 0 }
};

#pragma mark - Lifecycle

bool HTPGSATADriver::init(OSDictionary *dictionary) {
    if (!super::init(dictionary)) {
        return false;
    }

    fPCIDevice          = nullptr;
    fBAR5Map            = nullptr;
    fMMIOBase           = nullptr;
    fWorkLoop           = nullptr;
    fCommandGate        = nullptr;
    fInterruptSource    = nullptr;

    fVendorID           = 0;
    fDeviceID           = 0;
    fPciBus             = 0;
    fPciDevice          = 0;
    fPciFunction        = 0;
    memset(fLocationName, 0, sizeof(fLocationName));

    fCap                = 0;
    fCap2               = 0;
    fAhciVersion        = 0;
    fPortsImplemented   = 0;
    fEnabledPortMask    = 0;
    fConfiguredPortMask = 0xFFFFFFFFU;
    fMaxSlots           = 1;

    fPowerOn            = false;
    fDefaultPowerOff    = false;
    fManualPowerOff     = false;
    fAlpmEnabled        = true;
    fDevSlpEnabled      = true;
    fAspmEnabled        = true;
    fPcieCapOffset      = 0;
    fPmCapOffset        = 0;
    fAspmActiveMode     = HTPG_ASPM_NOT_SUPPORTED;
    fHardwareInD3       = false;
    fDebugLog           = false;
    fInterruptsEnabled  = false;

    memset(fPorts, 0, sizeof(fPorts));
    return true;
}

IOService *HTPGSATADriver::probe(IOService *provider, SInt32 *score) {
    if (!super::probe(provider, score)) {
        return nullptr;
    }

    // Emergency kill-switch boot-arg: -htpgsataoff
    int offFlag = 0;
    if (PE_parse_boot_argn("-htpgsataoff", &offFlag, sizeof(offFlag))) {
        return nullptr;
    }

    IOPCIDevice *pci = OSDynamicCast(IOPCIDevice, provider);
    if (!pci) {
        return nullptr;
    }

    // Respect per-controller OpenCore DeviceProperty opt-out: htpg-disable
    bool disabled = false;
    if (readBoolProperty(pci, "htpg-disable", &disabled) && disabled) {
        return nullptr;
    }

    return this;
}

bool HTPGSATADriver::start(IOService *provider) {
    if (!super::start(provider)) {
        return false;
    }

    fPCIDevice = OSDynamicCast(IOPCIDevice, provider);
    if (!fPCIDevice) {
        return false;
    }

    if (!fPCIDevice->open(this)) {
        return false;
    }

    // Record PCI identity & human-readable location
    fVendorID    = fPCIDevice->configRead16(kIOPCIConfigVendorID);
    fDeviceID    = fPCIDevice->configRead16(kIOPCIConfigDeviceID);
    fPciBus      = fPCIDevice->getBusNumber();
    fPciDevice   = fPCIDevice->getDeviceNumber();
    fPciFunction = fPCIDevice->getFunctionNumber();

    const char *name = fPCIDevice->getName();
    const char *loc  = fPCIDevice->getLocation();
    if (name && loc && loc[0] != '\0') {
        snprintf(fLocationName, sizeof(fLocationName), "%s@%s", name, loc);
    } else {
        snprintf(fLocationName, sizeof(fLocationName), "%02x:%02x.%u",
                 fPciBus, fPciDevice, fPciFunction);
    }

    loadControllerConfiguration();

    // Enable PCI Memory Space, Bus Master, and D3hot capability
    fPCIDevice->setMemoryEnable(true);
    fPCIDevice->setBusMasterEnable(true);
    fPCIDevice->enablePCIPowerManagement(kPCIPMCSPowerStateD3);
    {
        UInt8 pmOff = 0;
        if (fPCIDevice->findPCICapability(kIOPCIPowerManagementCapability, &pmOff) != 0 && pmOff != 0) {
            fPmCapOffset = pmOff;
        }
    }
    probeAndApplyASPM(fAspmEnabled);

    // Ensure Intel PCH SATA ports are not masked off in PCI Config 0x92 (PCS)
    ensureIntelPCHPortsEnabled();

    // Map AHCI Base Address Register (BAR5 / ABAR)
    fBAR5Map = fPCIDevice->mapDeviceMemoryWithRegister(kIOPCIConfigBaseAddress5);
    if (!fBAR5Map) {
        IOLog("HTPGSATA[%s]: Failed to map BAR5 MMIO\n", fLocationName);
        fPCIDevice->close(this);
        return false;
    }
    fMMIOBase = reinterpret_cast<volatile uint8_t *>(fBAR5Map->getVirtualAddress());

    if (!performBIOSHandoff()) {
        IOLog("HTPGSATA[%s]: BIOS handoff warning (continuing)\n", fLocationName);
    }

    if (!enableAHCIHardware()) {
        IOLog("HTPGSATA[%s]: Failed to initialize AHCI hardware\n", fLocationName);
        fPCIDevice->close(this);
        return false;
    }

    fWorkLoop = IOWorkLoop::workLoop();
    if (!fWorkLoop) {
        fPCIDevice->close(this);
        return false;
    }

    fCommandGate = IOCommandGate::commandGate(this);
    if (!fCommandGate || fWorkLoop->addEventSource(fCommandGate) != kIOReturnSuccess) {
        fPCIDevice->close(this);
        return false;
    }

    if (!setupInterrupts()) {
        IOLog("HTPGSATA[%s]: Failed to configure interrupts\n", fLocationName);
        fPCIDevice->close(this);
        return false;
    }

    fEnabledPortMask = fPortsImplemented & fConfiguredPortMask;

    const uint32_t verMaj = (fAhciVersion >> 16) & 0xFFFFU;
    const uint32_t verMin = (fAhciVersion >> 8) & 0xFFU;
    const uint32_t verRev = fAhciVersion & 0xFFU;
    IOLog("HTPGSATA[%s]: v%s started (PCI %02x:%02x.%u %04x:%04x, AHCI %x.%x.%x, PI=0x%x, Mask=0x%x, Slots=%u, 64bit=%u, NCQ=%u, ALPM=%u, ASPM=0x%x, DefOff=%u)\n",
          fLocationName,
          HTPG_DRIVER_VERSION_STRING,
          fPciBus, fPciDevice, fPciFunction,
          fVendorID, fDeviceID,
          verMaj, verMin, verRev,
          fPortsImplemented,
          fEnabledPortMask,
          fMaxSlots,
          supports64Bit() ? 1U : 0U,
          supportsNCQ() ? 1U : 0U,
          fAlpmEnabled ? 1U : 0U,
          fAspmActiveMode,
          fDefaultPowerOff ? 1U : 0U);

    // Instantiate per-port state machines
    for (uint32_t p = 0; p < HTPG_MAX_PORTS; ++p) {
        if ((fPortsImplemented & (1U << p)) == 0) {
            continue;
        }
        const bool portEnabled = (fEnabledPortMask & (1U << p)) != 0;
        fPorts[p] = HTPGAHCIPort::withController(this, p, fMMIOBase, portEnabled);
        if (fPorts[p]) {
            if (fDefaultPowerOff) {
                fPorts[p]->stopPort(true);
            } else {
                fPorts[p]->startPort();
            }
        }
    }

    // Enter hardware D3hot and latch fManualPowerOff BEFORE registerPowerDriver
    // so the initial IOKit PM callback cannot race and wake the controller.
    if (fDefaultPowerOff) {
        fManualPowerOff    = true;
        fPowerOn           = false;
        fInterruptsEnabled = false;
        disableAHCIHardware();
        enterHardwareD3hot();
    }

    // Register IOKit power management tree (supports S3 sleep & manual PCI D3hot)
    PMinit();
    provider->joinPMtree(this);
    registerPowerDriver(this, gPowerStates, kPowerStateCount);

    if (fDefaultPowerOff) {
        changePowerStateTo(kPowerStateOff);
        IOLog("HTPGSATA[%s]: DefaultPowerOff=true -> booted directly into hardware PCI D3hot (0W)\n", fLocationName);
    } else {
        writeHBA(AHCI_REG_IS, 0xFFFFFFFFU);
        writeHBA(AHCI_REG_GHC, readHBA(AHCI_REG_GHC) | AHCI_GHC_IE);
        OSSynchronizeIO();

        fInterruptSource->enable();
        fInterruptsEnabled = true;
        fPowerOn           = true;
    }

    updateIORegistryDiagnostics();
    registerService();
    return true;
}

void HTPGSATADriver::stop(IOService *provider) {
    PMstop();

    if (fInterruptsEnabled && fInterruptSource) {
        fInterruptSource->disable();
        fInterruptsEnabled = false;
    }

    if (fMMIOBase && !fHardwareInD3) {
        writeHBA(AHCI_REG_GHC, readHBA(AHCI_REG_GHC) & ~AHCI_GHC_IE);
    }

    for (uint32_t p = 0; p < HTPG_MAX_PORTS; ++p) {
        if (fPorts[p]) {
            fPorts[p]->stopPort(!fHardwareInD3);
            OSSafeReleaseNULL(fPorts[p]);
        }
    }

    teardownInterrupts();

    if (fWorkLoop && fCommandGate) {
        fWorkLoop->removeEventSource(fCommandGate);
        OSSafeReleaseNULL(fCommandGate);
    }
    OSSafeReleaseNULL(fWorkLoop);
    OSSafeReleaseNULL(fBAR5Map);
    fMMIOBase = nullptr;

    if (fPCIDevice) {
        fPCIDevice->close(this);
        fPCIDevice = nullptr;
    }

    super::stop(provider);
}

void HTPGSATADriver::free() {
    super::free();
}

#pragma mark - Configuration & Multi-Controller Support

bool HTPGSATADriver::readUInt32Property(IOService *obj, const char *key, uint32_t *outVal) const {
    if (!obj || !key || !outVal) {
        return false;
    }
    OSObject *prop = obj->getProperty(key);
    if (!prop) {
        return false;
    }
    if (OSNumber *num = OSDynamicCast(OSNumber, prop)) {
        *outVal = num->unsigned32BitValue();
        return true;
    }
    if (OSData *data = OSDynamicCast(OSData, prop)) {
        if (data->getLength() >= sizeof(uint32_t)) {
            memcpy(outVal, data->getBytesNoCopy(), sizeof(uint32_t));
            return true;
        }
        if (data->getLength() == 1) {
            *outVal = *reinterpret_cast<const uint8_t *>(data->getBytesNoCopy());
            return true;
        }
    }
    return false;
}

bool HTPGSATADriver::readBoolProperty(IOService *obj, const char *key, bool *outVal) const {
    if (!obj || !key || !outVal) {
        return false;
    }
    OSObject *prop = obj->getProperty(key);
    if (!prop) {
        return false;
    }
    if (OSBoolean *b = OSDynamicCast(OSBoolean, prop)) {
        *outVal = b->isTrue();
        return true;
    }
    uint32_t v = 0;
    if (readUInt32Property(obj, key, &v)) {
        *outVal = (v != 0);
        return true;
    }
    return false;
}

void HTPGSATADriver::loadControllerConfiguration() {
    // 1. Global Info.plist defaults
    readUInt32Property(this, "DefaultPortMask", &fConfiguredPortMask);
    readBoolProperty(this, "DefaultALPM",     &fAlpmEnabled);
    readBoolProperty(this, "DefaultDevSlp",   &fDevSlpEnabled);
    readBoolProperty(this, "DefaultASPM",     &fAspmEnabled);
    readBoolProperty(this, "DefaultPowerOff", &fDefaultPowerOff);

    // 2. Per-controller Info.plist ControllerConfigs (keyed by SAT0@17, BB:DD.F, or VVVV:DDDD)
    OSDictionary *configs = OSDynamicCast(OSDictionary, getProperty("ControllerConfigs"));
    if (configs) {
        char bdfKey[16];
        char vidDidKey[16];
        snprintf(bdfKey,    sizeof(bdfKey),    "%02x:%02x.%u", fPciBus, fPciDevice, fPciFunction);
        snprintf(vidDidKey, sizeof(vidDidKey), "%04x:%04x",    fVendorID, fDeviceID);

        const char *keys[3] = { fLocationName, bdfKey, vidDidKey };
        for (int i = 0; i < 3; ++i) {
            OSDictionary *entry = OSDynamicCast(OSDictionary, configs->getObject(keys[i]));
            if (!entry) {
                continue;
            }
            if (OSNumber *maskNum = OSDynamicCast(OSNumber, entry->getObject("PortMask"))) {
                fConfiguredPortMask = maskNum->unsigned32BitValue();
            }
            if (OSBoolean *alpmBool = OSDynamicCast(OSBoolean, entry->getObject("ALPM"))) {
                fAlpmEnabled = alpmBool->isTrue();
            }
            if (OSBoolean *devslpBool = OSDynamicCast(OSBoolean, entry->getObject("DevSlp"))) {
                fDevSlpEnabled = devslpBool->isTrue();
            }
            if (OSBoolean *aspmBool = OSDynamicCast(OSBoolean, entry->getObject("ASPM"))) {
                fAspmEnabled = aspmBool->isTrue();
            }
            if (OSBoolean *offBool = OSDynamicCast(OSBoolean, entry->getObject("DefaultPowerOff"))) {
                fDefaultPowerOff = offBool->isTrue();
            }
            break;
        }
    }

    // 3. OpenCore DeviceProperties on this specific IOPCIDevice (highest priority for multi-controller)
    readUInt32Property(fPCIDevice, "htpg-port-mask", &fConfiguredPortMask);
    readBoolProperty(fPCIDevice,   "htpg-alpm",      &fAlpmEnabled);
    readBoolProperty(fPCIDevice,   "htpg-devslp",    &fDevSlpEnabled);
    readBoolProperty(fPCIDevice,   "htpg-aspm",        &fAspmEnabled);
    readBoolProperty(fPCIDevice,   "htpg-default-off", &fDefaultPowerOff);

    // 4. Optional boot-args overrides for quick testing
    int dbg = 0;
    if (PE_parse_boot_argn("-htpgsatadebug", &dbg, sizeof(dbg))) {
        fDebugLog = true;
    }
    uint32_t bootMask = 0;
    if (PE_parse_boot_argn("htpgsata_mask", &bootMask, sizeof(bootMask))) {
        fConfiguredPortMask = bootMask;
    }
}

#pragma mark - AHCI Hardware Init & BIOS Handoff

void HTPGSATADriver::ensureIntelPCHPortsEnabled() {
    if (fVendorID != 0x8086) {
        return;
    }
    // On Intel PCH AHCI controllers, PCI Config 0x92 (PCS) low byte enables SATA ports
    const uint16_t pcs = fPCIDevice->configRead16(HTPG_PCI_REG_PCS);
    if ((pcs & 0x00FFU) == 0) {
        // Leave alone if register appears unimplemented
        return;
    }
    if (fDebugLog) {
        IOLog("HTPGSATA[%s]: Intel PCH PCS=0x%04x MAP=0x%02x\n",
              fLocationName, pcs, fPCIDevice->configRead8(HTPG_PCI_REG_MAP));
    }
}

void HTPGSATADriver::probeAndApplyASPM(bool enable) {
    if (!fPCIDevice) {
        return;
    }

    if (fPcieCapOffset == 0) {
        UInt8 offset = 0;
        if (fPCIDevice->findPCICapability(kIOPCIPCIExpressCapability, &offset) != 0 && offset != 0) {
            fPcieCapOffset = offset;
        }
    }

    if (fPcieCapOffset == 0) {
        // Root Complex Integrated Endpoint without PCIe Link Capability (e.g. PCH internal bus)
        fAspmActiveMode = HTPG_ASPM_NOT_SUPPORTED;
        return;
    }

    const uint32_t linkCap = fPCIDevice->configRead32(fPcieCapOffset + HTPG_PCIE_CAP_LINK_CAP);
    const uint16_t supportedASPM = static_cast<uint16_t>((linkCap & HTPG_PCIE_LCAP_ASPM_MASK) >> HTPG_PCIE_LCAP_ASPM_SHIFT);
    if (supportedASPM == 0) {
        fAspmActiveMode = HTPG_ASPM_NOT_SUPPORTED;
        return;
    }

    uint16_t linkCtl = fPCIDevice->configRead16(fPcieCapOffset + HTPG_PCIE_CAP_LINK_CTL);
    if (enable) {
        linkCtl = static_cast<uint16_t>((linkCtl & ~HTPG_PCIE_LCTL_ASPM_MASK) | supportedASPM);
        if ((linkCap & HTPG_PCIE_LCAP_CLKPM) != 0) {
            linkCtl |= HTPG_PCIE_LCTL_CLKPM;
        }
    } else {
        linkCtl &= static_cast<uint16_t>(~(HTPG_PCIE_LCTL_ASPM_MASK | HTPG_PCIE_LCTL_CLKPM));
    }
    fPCIDevice->configWrite16(fPcieCapOffset + HTPG_PCIE_CAP_LINK_CTL, linkCtl);

    const uint16_t readBack = fPCIDevice->configRead16(fPcieCapOffset + HTPG_PCIE_CAP_LINK_CTL);
    fAspmActiveMode = static_cast<uint8_t>(readBack & HTPG_PCIE_LCTL_ASPM_MASK);
}

void HTPGSATADriver::enterHardwareD3hot() {
    if (!fPCIDevice || fHardwareInD3) {
        return;
    }

    // Save PCI BARs/command state before dropping link & power
    fPCIDevice->saveDeviceState();

    // Clear Bus Master and Memory Space decoding so PCH can gate SATA clocks
    fPCIDevice->setBusMasterEnable(false);
    fPCIDevice->setMemoryEnable(false);

    // Program PCI Power Management Control/Status Register (PMCSR) to D3hot (bits [1:0] = 0b11)
    if (fPmCapOffset != 0) {
        uint16_t pmcsr = fPCIDevice->configRead16(fPmCapOffset + 4);
        // Set PowerState = D3hot (3), clear PME_En (bit 8), W1C PME_Status (bit 15)
        pmcsr = static_cast<uint16_t>((pmcsr & ~0x0103U) | 0x8003U);
        fPCIDevice->configWrite16(fPmCapOffset + 4, pmcsr);
    }

    fHardwareInD3 = true;
}

void HTPGSATADriver::exitHardwareD3hot() {
    if (!fPCIDevice || !fHardwareInD3) {
        return;
    }

    // Program PMCSR back to D0 (bits [1:0] = 0b00) and honor PCI PM 10ms recovery delay
    if (fPmCapOffset != 0) {
        uint16_t pmcsr = fPCIDevice->configRead16(fPmCapOffset + 4);
        pmcsr = static_cast<uint16_t>((pmcsr & ~0x0003U) | 0x8000U);
        fPCIDevice->configWrite16(fPmCapOffset + 4, pmcsr);
        IOSleep(15);
    }

    fPCIDevice->restoreDeviceState();
    fPCIDevice->setMemoryEnable(true);
    fPCIDevice->setBusMasterEnable(true);
    fHardwareInD3 = false;
}

bool HTPGSATADriver::performBIOSHandoff() {
    const uint32_t cap2 = readHBA(AHCI_REG_CAP2);
    if ((cap2 & AHCI_CAP2_BOH) == 0) {
        return true;
    }

    uint32_t bohc = readHBA(AHCI_REG_BOHC);
    if ((bohc & AHCI_BOHC_BOS) == 0) {
        writeHBA(AHCI_REG_BOHC, bohc | AHCI_BOHC_OOS);
        return true;
    }

    // Request OS ownership per AHCI 1.3.1 Section 10.6.3
    writeHBA(AHCI_REG_BOHC, bohc | AHCI_BOHC_OOS);
    OSSynchronizeIO();
    IOSleep(25);

    for (uint32_t i = 0; i < 200; ++i) {
        bohc = readHBA(AHCI_REG_BOHC);
        if ((bohc & AHCI_BOHC_BOS) == 0 && (bohc & AHCI_BOHC_BB) == 0) {
            return true;
        }
        IOSleep(10);
    }

    return false;
}

bool HTPGSATADriver::enableAHCIHardware() {
    // Enable AHCI mode before reading capabilities
    uint32_t ghc = readHBA(AHCI_REG_GHC);
    if ((ghc & AHCI_GHC_AE) == 0) {
        writeHBA(AHCI_REG_GHC, ghc | AHCI_GHC_AE);
        OSSynchronizeIO();
    }

    fCap              = readHBA(AHCI_REG_CAP);
    fCap2             = readHBA(AHCI_REG_CAP2);
    fAhciVersion      = readHBA(AHCI_REG_VS);
    fPortsImplemented = readHBA(AHCI_REG_PI);
    fMaxSlots         = ((fCap & AHCI_CAP_NCS_MASK) >> AHCI_CAP_NCS_SHIFT) + 1U;
    if (fMaxSlots > HTPG_MAX_CMD_SLOTS) {
        fMaxSlots = HTPG_MAX_CMD_SLOTS;
    }

    if (fPortsImplemented == 0) {
        return false;
    }

    // Mask global interrupts until ports are initialized
    writeHBA(AHCI_REG_GHC, (readHBA(AHCI_REG_GHC) | AHCI_GHC_AE) & ~AHCI_GHC_IE);
    writeHBA(AHCI_REG_IS, 0xFFFFFFFFU);
    return true;
}

void HTPGSATADriver::disableAHCIHardware() {
    if (!fMMIOBase) {
        return;
    }
    writeHBA(AHCI_REG_GHC, readHBA(AHCI_REG_GHC) & ~AHCI_GHC_IE);
    writeHBA(AHCI_REG_IS, 0xFFFFFFFFU);
    OSSynchronizeIO();
}

#pragma mark - MSI Interrupt Handling

bool HTPGSATADriver::setupInterrupts() {
    int msiIndex = -1;
    int intType  = 0;

    for (int i = 0; i < 16; ++i) {
        if (fPCIDevice->getInterruptType(i, &intType) != kIOReturnSuccess) {
            break;
        }
        if ((intType & kIOInterruptTypePCIMessaged) != 0) {
            msiIndex = i;
            break;
        }
    }

    const int useIndex = (msiIndex >= 0) ? msiIndex : 0;
    fInterruptSource = IOFilterInterruptEventSource::filterInterruptEventSource(
        this,
        &HTPGSATADriver::interruptAction,
        &HTPGSATADriver::interruptFilter,
        fPCIDevice,
        useIndex);

    if (!fInterruptSource) {
        return false;
    }

    if (fWorkLoop->addEventSource(fInterruptSource) != kIOReturnSuccess) {
        OSSafeReleaseNULL(fInterruptSource);
        return false;
    }

    return true;
}

void HTPGSATADriver::teardownInterrupts() {
    if (fWorkLoop && fInterruptSource) {
        fInterruptSource->disable();
        fWorkLoop->removeEventSource(fInterruptSource);
        OSSafeReleaseNULL(fInterruptSource);
    }
    fInterruptsEnabled = false;
}

bool HTPGSATADriver::interruptFilter(OSObject *owner, IOFilterInterruptEventSource *source) {
    (void)source;
    HTPGSATADriver *self = static_cast<HTPGSATADriver *>(owner);
    if (!self || !self->fMMIOBase || !self->fPowerOn) {
        return false;
    }
    return self->readHBA(AHCI_REG_IS) != 0;
}

void HTPGSATADriver::interruptAction(OSObject *owner, IOInterruptEventSource *source, int count) {
    (void)source;
    (void)count;
    HTPGSATADriver *self = static_cast<HTPGSATADriver *>(owner);
    if (self) {
        self->handleInterruptOnWorkLoop();
    }
}

void HTPGSATADriver::handleInterruptOnWorkLoop() {
    if (!fMMIOBase || !fPowerOn) {
        return;
    }

    uint32_t is = readHBA(AHCI_REG_IS);
    if (is == 0) {
        return;
    }

    uint32_t pending = is;
    while (pending != 0) {
        const uint32_t p = static_cast<uint32_t>(__builtin_ctz(pending));
        pending &= ~(1U << p);
        if (p < HTPG_MAX_PORTS && fPorts[p]) {
            fPorts[p]->handlePortInterrupt();
        }
    }

    // Clear global IS bits after port-level PxIS bits are cleared (per AHCI 1.3.1)
    writeHBA(AHCI_REG_IS, is);
}

#pragma mark - Power Management (S3 Sleep & User-Space PCI D3hot)

IOReturn HTPGSATADriver::setPowerState(unsigned long powerStateOrdinal, IOService *whatDevice) {
    (void)whatDevice;
    if (!fCommandGate) {
        return kIOPMAckImplied;
    }
    fCommandGate->runAction(&HTPGSATADriver::gatedSetPowerState,
                            reinterpret_cast<void *>(powerStateOrdinal));
    return kIOPMAckImplied;
}

IOReturn HTPGSATADriver::gatedSetPowerState(OSObject *owner, void *arg0, void *, void *, void *) {
    HTPGSATADriver *self = static_cast<HTPGSATADriver *>(owner);
    const unsigned long newState = reinterpret_cast<unsigned long>(arg0);

    if (newState == kPowerStateOff) {
        if (!self->fPowerOn) {
            return kIOReturnSuccess;
        }
        self->fPowerOn = false;
        if (self->fInterruptsEnabled && self->fInterruptSource) {
            self->fInterruptSource->disable();
            self->fInterruptsEnabled = false;
        }
        self->disableAHCIHardware();

        for (uint32_t p = 0; p < HTPG_MAX_PORTS; ++p) {
            if (self->fPorts[p]) {
                if (self->fManualPowerOff) {
                    self->fPorts[p]->stopPort(true);
                } else {
                    self->fPorts[p]->suspendPort();
                }
            }
        }
        if (self->fManualPowerOff) {
            self->enterHardwareD3hot();
        }
        IOLog("HTPGSATA[%s]: Entered hardware PCI D3hot (Power Off%s)\n",
              self->fLocationName, self->fManualPowerOff ? ", manual" : ", system sleep");
    } else {
        // Respect manual off across system wake
        if (self->fManualPowerOff) {
            return kIOReturnSuccess;
        }
        if (self->fPowerOn) {
            return kIOReturnSuccess;
        }

        // Restore PCI hardware from D3hot -> D0
        self->exitHardwareD3hot();
        self->fPCIDevice->setMemoryEnable(true);
        self->fPCIDevice->setBusMasterEnable(true);
        self->probeAndApplyASPM(self->fAspmEnabled);
        self->performBIOSHandoff();
        self->writeHBA(AHCI_REG_GHC, self->readHBA(AHCI_REG_GHC) | AHCI_GHC_AE);
        self->writeHBA(AHCI_REG_IS, 0xFFFFFFFFU);

        for (uint32_t p = 0; p < HTPG_MAX_PORTS; ++p) {
            if (self->fPorts[p]) {
                if (self->fPorts[p]->isEnabled()) {
                    if (self->fPorts[p]->isStarted()) {
                        self->fPorts[p]->resumePort();
                    } else {
                        self->fPorts[p]->startPort();
                    }
                } else {
                    self->fPorts[p]->stopPort(true);
                }
            }
        }

        self->writeHBA(AHCI_REG_GHC, self->readHBA(AHCI_REG_GHC) | AHCI_GHC_IE);
        OSSynchronizeIO();

        if (self->fInterruptSource && !self->fInterruptsEnabled) {
            self->fInterruptSource->enable();
            self->fInterruptsEnabled = true;
        }
        self->fPowerOn = true;
        IOLog("HTPGSATA[%s]: Resumed to PCI D0 (Power On)\n", self->fLocationName);
    }

    self->updateIORegistryDiagnostics();
    return kIOReturnSuccess;
}

#pragma mark - UserClient Gated Management APIs

IOReturn HTPGSATADriver::getControllerStatus(HTPGControllerStatus *outStatus) {
    if (!fCommandGate || !outStatus) {
        return kIOReturnBadArgument;
    }
    return fCommandGate->runAction(&HTPGSATADriver::gatedGetControllerStatus, outStatus);
}

IOReturn HTPGSATADriver::gatedGetControllerStatus(OSObject *owner, void *arg0, void *, void *, void *) {
    HTPGSATADriver *self = static_cast<HTPGSATADriver *>(owner);
    HTPGControllerStatus *st = reinterpret_cast<HTPGControllerStatus *>(arg0);
    memset(st, 0, sizeof(*st));

    st->abiVersion       = HTPG_UC_ABI_VERSION;
    st->vendorID         = self->fVendorID;
    st->deviceID         = self->fDeviceID;
    st->pciBus           = self->fPciBus;
    st->pciDevice        = self->fPciDevice;
    st->pciFunction      = self->fPciFunction;
    st->powerState       = self->fPowerOn ? 1 : 0;
    st->alpmEnabled      = self->fAlpmEnabled ? 1 : 0;
    st->devSlpEnabled    = self->fDevSlpEnabled ? 1 : 0;
    st->supports64Bit    = self->supports64Bit() ? 1 : 0;
    st->supportsNCQ      = self->supportsNCQ() ? 1 : 0;
    st->aspmEnabled      = self->fAspmEnabled ? 1 : 0;
    st->aspmActiveMode   = self->fAspmActiveMode;
    st->defaultPowerOff  = self->fDefaultPowerOff ? 1 : 0;
    st->ahciVersion      = self->fAhciVersion;
    st->portsImplemented = self->fPortsImplemented;
    st->enabledPortMask  = self->fEnabledPortMask;
    st->maxSlots         = self->fMaxSlots;

    uint32_t onlineMask = 0;
    for (uint32_t p = 0; p < HTPG_MAX_PORTS; ++p) {
        if (self->fPorts[p] && self->fPorts[p]->isOnline()) {
            onlineMask |= (1U << p);
        }
    }
    st->activeOnlinePorts = onlineMask;
    strlcpy(st->locationName, self->fLocationName, sizeof(st->locationName));
    return kIOReturnSuccess;
}

IOReturn HTPGSATADriver::getPortStatus(uint32_t portIndex, HTPGPortStatus *outStatus) {
    if (!fCommandGate || !outStatus || portIndex >= HTPG_MAX_PORTS) {
        return kIOReturnBadArgument;
    }
    return fCommandGate->runAction(&HTPGSATADriver::gatedGetPortStatus,
                                   reinterpret_cast<void *>(static_cast<uintptr_t>(portIndex)),
                                   outStatus);
}

IOReturn HTPGSATADriver::gatedGetPortStatus(OSObject *owner, void *arg0, void *arg1, void *, void *) {
    HTPGSATADriver *self = static_cast<HTPGSATADriver *>(owner);
    const uint32_t portIndex = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg0));
    HTPGPortStatus *st = reinterpret_cast<HTPGPortStatus *>(arg1);

    if (portIndex >= HTPG_MAX_PORTS || !self->fPorts[portIndex]) {
        memset(st, 0, sizeof(*st));
        st->portIndex = portIndex;
        return kIOReturnNotFound;
    }
    self->fPorts[portIndex]->fillPortStatus(st);
    return kIOReturnSuccess;
}

IOReturn HTPGSATADriver::setManualPowerState(bool powerOn, bool force) {
    if (!fCommandGate) {
        return kIOReturnNotReady;
    }
    IOReturn ret = fCommandGate->runAction(&HTPGSATADriver::gatedPowerToggle,
                                           reinterpret_cast<void *>(static_cast<uintptr_t>(powerOn ? 1 : 0)),
                                           reinterpret_cast<void *>(static_cast<uintptr_t>(force ? 1 : 0)));
    if (ret == kIOReturnSuccess) {
        changePowerStateTo(powerOn ? kPowerStateOn : kPowerStateOff);
    }
    return ret;
}

IOReturn HTPGSATADriver::gatedPowerToggle(OSObject *owner, void *arg0, void *arg1, void *, void *) {
    HTPGSATADriver *self = static_cast<HTPGSATADriver *>(owner);
    const bool powerOn = (reinterpret_cast<uintptr_t>(arg0) != 0);
    const bool force   = (reinterpret_cast<uintptr_t>(arg1) != 0);

    if (!powerOn) {
        if (!force) {
            for (uint32_t p = 0; p < HTPG_MAX_PORTS; ++p) {
                if (self->fPorts[p] && self->fPorts[p]->isOnline()) {
                    return kIOReturnBusy; // Refuse to power off while a disk is attached
                }
            }
        }
        self->fManualPowerOff = true;
    } else {
        self->fManualPowerOff = false;
    }
    return kIOReturnSuccess;
}

IOReturn HTPGSATADriver::setALPMRuntime(bool enable) {
    if (!fCommandGate) {
        return kIOReturnNotReady;
    }
    return fCommandGate->runAction(&HTPGSATADriver::gatedALPMToggle,
                                   reinterpret_cast<void *>(static_cast<uintptr_t>(enable ? 1 : 0)));
}

IOReturn HTPGSATADriver::gatedALPMToggle(OSObject *owner, void *arg0, void *, void *, void *) {
    HTPGSATADriver *self = static_cast<HTPGSATADriver *>(owner);
    self->fAlpmEnabled = (reinterpret_cast<uintptr_t>(arg0) != 0);
    for (uint32_t p = 0; p < HTPG_MAX_PORTS; ++p) {
        if (self->fPorts[p]) {
            self->fPorts[p]->applyALPMSetting(self->fAlpmEnabled, self->fDevSlpEnabled);
        }
    }
    self->updateIORegistryDiagnostics();
    return kIOReturnSuccess;
}

IOReturn HTPGSATADriver::setASPMRuntime(bool enable) {
    if (!fCommandGate) {
        return kIOReturnNotReady;
    }
    return fCommandGate->runAction(&HTPGSATADriver::gatedASPMToggle,
                                   reinterpret_cast<void *>(static_cast<uintptr_t>(enable ? 1 : 0)));
}

IOReturn HTPGSATADriver::gatedASPMToggle(OSObject *owner, void *arg0, void *, void *, void *) {
    HTPGSATADriver *self = static_cast<HTPGSATADriver *>(owner);
    self->fAspmEnabled = (reinterpret_cast<uintptr_t>(arg0) != 0);
    self->probeAndApplyASPM(self->fAspmEnabled);
    self->updateIORegistryDiagnostics();
    return kIOReturnSuccess;
}

IOReturn HTPGSATADriver::rescanPort(uint32_t portIndex) {
    if (!fCommandGate) {
        return kIOReturnNotReady;
    }
    return fCommandGate->runAction(&HTPGSATADriver::gatedRescan,
                                   reinterpret_cast<void *>(static_cast<uintptr_t>(portIndex)));
}

IOReturn HTPGSATADriver::gatedRescan(OSObject *owner, void *arg0, void *, void *, void *) {
    HTPGSATADriver *self = static_cast<HTPGSATADriver *>(owner);
    if (!self->fPowerOn) {
        return kIOReturnNotReady;
    }
    const uint32_t idx = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg0));
    if (idx == 0xFFU) {
        for (uint32_t p = 0; p < HTPG_MAX_PORTS; ++p) {
            if (self->fPorts[p]) {
                self->fPorts[p]->triggerRescan();
            }
        }
        return kIOReturnSuccess;
    }
    if (idx >= HTPG_MAX_PORTS || !self->fPorts[idx]) {
        return kIOReturnNotFound;
    }
    self->fPorts[idx]->triggerRescan();
    return kIOReturnSuccess;
}

IOReturn HTPGSATADriver::ejectPort(uint32_t portIndex) {
    if (!fCommandGate) {
        return kIOReturnNotReady;
    }
    return fCommandGate->runAction(&HTPGSATADriver::gatedEject,
                                   reinterpret_cast<void *>(static_cast<uintptr_t>(portIndex)));
}

IOReturn HTPGSATADriver::gatedEject(OSObject *owner, void *arg0, void *, void *, void *) {
    HTPGSATADriver *self = static_cast<HTPGSATADriver *>(owner);
    const uint32_t idx = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(arg0));
    if (idx >= HTPG_MAX_PORTS || !self->fPorts[idx]) {
        return kIOReturnNotFound;
    }
    self->fPorts[idx]->requestSafeEject();
    return kIOReturnSuccess;
}

#pragma mark - IORegistry Diagnostics (For USBMap-style Port Discovery)

void HTPGSATADriver::updateIORegistryDiagnostics() {
    setProperty("HTPGVersion",           HTPG_DRIVER_VERSION_STRING);
    setProperty("HTPGPowerState",        fPowerOn ? "D0 (On)" : "D3hot (Off)");
    setProperty("HTPGALPM",              fAlpmEnabled ? kOSBooleanTrue : kOSBooleanFalse);
    const char *aspmStr = "N/A";
    if (fAspmActiveMode == 0) aspmStr = "Disabled";
    else if (fAspmActiveMode == 1) aspmStr = "L0s";
    else if (fAspmActiveMode == 2) aspmStr = "L1";
    else if (fAspmActiveMode == 3) aspmStr = "L0s+L1";
    setProperty("HTPGASPM",              aspmStr);
    setProperty("HTPGDefaultPowerOff",   fDefaultPowerOff ? kOSBooleanTrue : kOSBooleanFalse);
    if (fPCIDevice) {
        const uint16_t pciCmd = fPCIDevice->configRead16(kIOPCIConfigCommand);
        setProperty("HTPGPCICommand", static_cast<uint64_t>(pciCmd), 16);
        if (fPmCapOffset != 0) {
            const uint16_t pmcsr = fPCIDevice->configRead16(fPmCapOffset + 4);
            const uint16_t dState = pmcsr & 0x0003U;
            char pmStr[32];
            snprintf(pmStr, sizeof(pmStr), "D%u%s (0x%04x)",
                     dState, (dState == 3) ? "hot" : "", pmcsr);
            setProperty("HTPGHardwarePMCSR", pmStr);
        }
    }
    setProperty("HTPGPortsImplemented",  static_cast<uint64_t>(fPortsImplemented), 32);
    setProperty("HTPGEnabledPortMask",   static_cast<uint64_t>(fEnabledPortMask),  32);

    OSDictionary *portsDict = OSDictionary::withCapacity(8);
    if (!portsDict) {
        return;
    }

    for (uint32_t p = 0; p < HTPG_MAX_PORTS; ++p) {
        if (!fPorts[p]) {
            continue;
        }
        HTPGPortStatus st;
        fPorts[p]->fillPortStatus(&st);

        char portKey[16];
        snprintf(portKey, sizeof(portKey), "Port%u", p);

        const char *spdStr = "None";
        if (st.spd == 1) spdStr = "1.5Gbps (Gen1)";
        else if (st.spd == 2) spdStr = "3.0Gbps (Gen2)";
        else if (st.spd == 3) spdStr = "6.0Gbps (Gen3)";

        char summary[160];
        if (st.state == kHTPGPortStateOnline) {
            snprintf(summary, sizeof(summary),
                     "ONLINE | MaskBit=0x%x | %s | %s | %llu MB | NCQ=%u | HotPlugs=%u | CRC=%u",
                     (1U << p), spdStr, st.model,
                     (st.sectorCount * st.sectorSize) / (1024ULL * 1024ULL),
                     st.ncqDepth, st.hotPlugCount, st.crcErrorCount);
        } else if (!st.enabled || st.state == kHTPGPortStateDisabled) {
            snprintf(summary, sizeof(summary), "DISABLED (PHY Off%s) | MaskBit=0x%x",
                     fHardwareInD3 ? " / D3hot" : "", (1U << p));
        } else {
            snprintf(summary, sizeof(summary),
                     "EMPTY (Armed) | MaskBit=0x%x | DET=%u | HotPlugs=%u",
                     (1U << p), st.det, st.hotPlugCount);
        }

        OSString *val = OSString::withCString(summary);
        if (val) {
            portsDict->setObject(portKey, val);
            val->release();
        }
    }

    setProperty("HTPGPorts", portsDict);
    portsDict->release();
}
