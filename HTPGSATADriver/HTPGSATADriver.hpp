// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Angus. All rights reserved.
// Any derivative work or reference must remain open-source under GPLv3 and retain author attribution.
//
//  HTPGSATADriver.hpp
//  HTPGSATADriver
//
//  Clean-room AHCI 1.3.1 hot-plug SATA/eSATA driver for macOS 11.5 - 26.5+.
//  Supports multi-controller isolation, USBMap-style per-port mask tuning,
//  32-slot 64-bit NCQ DMA, HIPM/DIPM/DevSlp, and user-space PCI D3hot toggle.
//

#ifndef HTPGSATADriver_hpp
#define HTPGSATADriver_hpp

#include <IOKit/IOService.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOCommandGate.h>
#include <IOKit/IOFilterInterruptEventSource.h>
#include <IOKit/pci/IOPCIDevice.h>
#include <IOKit/IOMemoryDescriptor.h>

#include "HTPGAHCIRegs.hpp"

class HTPGAHCIPort;

class HTPGSATADriver : public IOService {
    OSDeclareDefaultStructors(HTPGSATADriver)

public:
    virtual bool init(OSDictionary *dictionary = nullptr) override;
    virtual IOService *probe(IOService *provider, SInt32 *score) override;
    virtual bool start(IOService *provider) override;
    virtual void stop(IOService *provider) override;
    virtual void free() override;

    // Power management (0 = PCI D3hot Off, 1 = PCI D0 On)
    virtual IOReturn setPowerState(unsigned long powerStateOrdinal,
                                   IOService    *whatDevice) override;

    // UserClient management APIs (executed safely via fCommandGate)
    IOReturn getControllerStatus(HTPGControllerStatus *outStatus);
    IOReturn getPortStatus(uint32_t portIndex, HTPGPortStatus *outStatus);
    IOReturn setManualPowerState(bool powerOn, bool force);
    IOReturn setALPMRuntime(bool enable);
    IOReturn setASPMRuntime(bool enable);
    IOReturn rescanPort(uint32_t portIndex);
    IOReturn ejectPort(uint32_t portIndex);

    // Helpers for HTPGAHCIPort
    IOWorkLoop    *getControllerWorkLoop() const { return fWorkLoop; }
    IOCommandGate *getCommandGate() const { return fCommandGate; }
    uint32_t       getCap() const { return fCap; }
    uint32_t       getCap2() const { return fCap2; }
    uint32_t       getMaxSlots() const { return fMaxSlots; }
    bool           supports64Bit() const { return (fCap & AHCI_CAP_S64A) != 0; }
    bool           supportsNCQ() const { return (fCap & AHCI_CAP_SNCQ) != 0; }
    bool           isALPMAllowed() const { return fAlpmEnabled; }
    bool           isDevSlpAllowed() const { return fDevSlpEnabled; }
    bool           isDebugLogging() const { return fDebugLog; }
    const char    *getLocationName() const { return fLocationName; }

    void updateIORegistryDiagnostics();

private:
    // MMIO helpers
    inline uint32_t readHBA(uint32_t offset) const {
        return *reinterpret_cast<volatile uint32_t *>(fMMIOBase + offset);
    }
    inline void writeHBA(uint32_t offset, uint32_t value) const {
        *reinterpret_cast<volatile uint32_t *>(fMMIOBase + offset) = value;
    }

    // Initialization helpers
    void loadControllerConfiguration();
    bool readUInt32Property(IOService *obj, const char *key, uint32_t *outVal) const;
    bool readBoolProperty(IOService *obj, const char *key, bool *outVal) const;
    bool performBIOSHandoff();
    bool enableAHCIHardware();
    void disableAHCIHardware();
    bool setupInterrupts();
    void teardownInterrupts();
    void ensureIntelPCHPortsEnabled();
    void probeAndApplyASPM(bool enable);
    void enterHardwareD3hot();
    void exitHardwareD3hot();

    // Interrupt callbacks
    static bool interruptFilter(OSObject *owner, IOFilterInterruptEventSource *source);
    static void interruptAction(OSObject *owner, IOInterruptEventSource *source, int count);
    void handleInterruptOnWorkLoop();

    // Gated actions
    static IOReturn gatedPowerToggle(OSObject *owner, void *arg0, void *arg1, void *arg2, void *arg3);
    static IOReturn gatedALPMToggle(OSObject *owner, void *arg0, void *arg1, void *arg2, void *arg3);
    static IOReturn gatedASPMToggle(OSObject *owner, void *arg0, void *arg1, void *arg2, void *arg3);
    static IOReturn gatedRescan(OSObject *owner, void *arg0, void *arg1, void *arg2, void *arg3);
    static IOReturn gatedEject(OSObject *owner, void *arg0, void *arg1, void *arg2, void *arg3);
    static IOReturn gatedGetControllerStatus(OSObject *owner, void *arg0, void *arg1, void *arg2, void *arg3);
    static IOReturn gatedGetPortStatus(OSObject *owner, void *arg0, void *arg1, void *arg2, void *arg3);
    static IOReturn gatedSetPowerState(OSObject *owner, void *arg0, void *arg1, void *arg2, void *arg3);

    // Hardware handles
    IOPCIDevice                  *fPCIDevice;
    IOMemoryMap                  *fBAR5Map;
    volatile uint8_t             *fMMIOBase;
    IOWorkLoop                   *fWorkLoop;
    IOCommandGate                *fCommandGate;
    IOFilterInterruptEventSource *fInterruptSource;

    // PCI identity
    uint16_t fVendorID;
    uint16_t fDeviceID;
    uint8_t  fPciBus;
    uint8_t  fPciDevice;
    uint8_t  fPciFunction;
    char     fLocationName[64];

    // AHCI capabilities
    uint32_t fCap;
    uint32_t fCap2;
    uint32_t fAhciVersion;
    uint32_t fPortsImplemented;
    uint32_t fEnabledPortMask;
    uint32_t fConfiguredPortMask;
    uint32_t fMaxSlots;

    // Power & configuration flags
    bool     fPowerOn;
    bool     fDefaultPowerOff;
    bool     fManualPowerOff;
    bool     fAlpmEnabled;
    bool     fDevSlpEnabled;
    bool     fAspmEnabled;
    uint8_t  fPcieCapOffset;
    uint8_t  fPmCapOffset;
    uint8_t  fAspmActiveMode;
    bool     fHardwareInD3;
    bool     fDebugLog;
    bool     fInterruptsEnabled;

    // Per-port objects
    HTPGAHCIPort *fPorts[HTPG_MAX_PORTS];
};

#endif /* HTPGSATADriver_hpp */
