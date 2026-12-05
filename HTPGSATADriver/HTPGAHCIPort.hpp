// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Angus. All rights reserved.
// Any derivative work or reference must remain open-source under GPLv3 and retain author attribution.
//
//  HTPGAHCIPort.hpp
//  HTPGSATADriver
//
//  Per-port AHCI state machine: 32-slot NCQ async DMA, hot-plug debounce,
//  surprise removal abort, HIPM/DIPM/DevSlp power management, and TRIM.
//

#ifndef HTPGAHCIPort_hpp
#define HTPGAHCIPort_hpp

#include <IOKit/IOService.h>
#include <IOKit/IOLocks.h>
#include <IOKit/IOTimerEventSource.h>
#include <IOKit/IOBufferMemoryDescriptor.h>
#include <IOKit/IODMACommand.h>
#include <IOKit/storage/IOBlockStorageDevice.h>
#include <libkern/c++/OSObject.h>

#include "HTPGAHCIRegs.hpp"

class HTPGSATADriver;
class HTPGBlockStorageDevice;

struct HTPGSlotContext {
    bool                inUse;
    bool                isNCQ;
    bool                isSync;
    bool                syncDone;
    IOReturn            syncStatus;
    uint64_t            byteCount;
    IOStorageCompletion completion;
};

class HTPGAHCIPort : public OSObject {
    OSDeclareDefaultStructors(HTPGAHCIPort)

public:
    static HTPGAHCIPort *withController(HTPGSATADriver *controller,
                                        uint32_t        portIndex,
                                        volatile uint8_t *mmioBase,
                                        bool            enabled);

    bool initWithController(HTPGSATADriver   *controller,
                            uint32_t          portIndex,
                            volatile uint8_t *mmioBase,
                            bool              enabled);
    virtual void free() override;

    // Lifecycle (called on controller WorkLoop)
    bool startPort();
    void stopPort(bool disablePhy);
    void suspendPort();
    void resumePort();
    void triggerRescan();
    void requestSafeEject();

    // Runtime configuration
    void applyALPMSetting(bool alpmEnabled, bool devSlpEnabled);

    // Interrupt handling (called on controller WorkLoop from IOFilterInterruptEventSource action)
    void handlePortInterrupt();

    // Data path (called by HTPGBlockStorageDevice on arbitrary I/O threads)
    IOReturn submitAsyncReadWrite(IOMemoryDescriptor  *buffer,
                                  UInt64               block,
                                  UInt64               nblks,
                                  IOStorageAttributes *attributes,
                                  IOStorageCompletion *completion);
    IOReturn flushCache();
    IOReturn unmapExtents(IOBlockStorageDeviceExtent *extents, UInt32 extentsCount);
    IOReturn setWriteCache(bool enable);
    IOReturn standbyImmediate();

    // Status & diagnostics
    bool isOnline() const { return fState == kHTPGPortStateOnline && fBlockDevice != nullptr; }
    bool isEnabled() const { return fEnabled; }
    bool isStarted() const { return fStarted; }
    uint32_t getPortIndex() const { return fPortIndex; }
    void fillPortStatus(HTPGPortStatus *outStatus) const;

    // Drive identity getters for HTPGBlockStorageDevice
    const char *getModel() const { return fModel; }
    const char *getSerial() const { return fSerial; }
    const char *getFirmware() const { return fFirmware; }
    uint32_t    getSectorSize() const { return fSectorSize; }
    uint64_t    getSectorCount() const { return fSectorCount; }
    bool        isSSD() const { return fIsSSD; }
    bool        supportsTRIM() const { return fSupportsTRIM; }
    bool        isWriteCacheEnabled() const { return fWriteCacheEnabled; }
    uint32_t    getMaxSegmentCount() const { return HTPG_MAX_PRDT_ENTRIES; }

private:
    // MMIO helpers
    inline uint32_t readReg(uint32_t offset) const {
        return *reinterpret_cast<volatile uint32_t *>(fPortMMIO + offset);
    }
    inline void writeReg(uint32_t offset, uint32_t value) const {
        *reinterpret_cast<volatile uint32_t *>(fPortMMIO + offset) = value;
    }

    // DMA allocation
    bool allocateDMABuffers();
    void freeDMABuffers();

    // Engine control
    bool startCommandEngine();
    bool stopCommandEngine();
    bool performCOMRESET();
    void configurePowerManagementRegisters();
    void disablePhyHardware();

    // WorkLoop timer & state transitions
    static void debounceTimerFired(OSObject *owner, IOTimerEventSource *sender);
    static void probeTimerFired(OSObject *owner, IOTimerEventSource *sender);
    void handleDebounceTimeout();
    void handleProbeStep();
    void completeOnlineProbe();
    void detachBlockDevice(bool surpriseRemoval);
    void abortAllInFlight(IOReturn abortStatus);
    void resetPortAfterError();

    // Synchronous internal ATA commands (run on WorkLoop or serialized)
    IOReturn issueSyncCommand(uint8_t  ataCmd,
                              uint8_t  feature,
                              uint8_t  count,
                              uint64_t lba,
                              bool     isWrite,
                              bool     hasData,
                              uint32_t dataLen,
                              uint32_t timeoutMs);
    bool parseIdentifyData(const uint16_t *idWords);
    static void copyTrimmedATAString(const uint16_t *words, size_t wordCount, char *dst, size_t dstSize);
    void configureDriveFeatures();

    // Member state
    HTPGSATADriver         *fController;
    volatile uint8_t       *fPortMMIO;
    uint32_t                fPortIndex;
    bool                    fEnabled;
    bool                    fStarted;
    bool                    fAlpmEnabled;
    bool                    fDevSlpEnabled;

    volatile uint32_t       fState;          // HTPGPortStateCode
    volatile bool           fDetaching;

    // Spinlock & slot tracking
    IOSimpleLock           *fSlotLock;
    IOLock                 *fSyncCmdLock;
    uint32_t                fActiveMask;     // Bitmask of slots currently in flight
    HTPGSlotContext         fSlots[HTPG_MAX_CMD_SLOTS];

    // Pre-allocated DMA buffers
    IOBufferMemoryDescriptor *fCmdListBuf;
    IOBufferMemoryDescriptor *fFisBuf;
    IOBufferMemoryDescriptor *fCmdTablesBuf;
    IOBufferMemoryDescriptor *fAuxDataBuf;   // 4KB page for IDENTIFY & DSM TRIM payload

    AHCICmdHeader          *fCmdList;
    uint8_t                *fFisArea;
    uint8_t                *fCmdTables;
    uint8_t                *fAuxData;

    uint64_t                fCmdListPhys;
    uint64_t                fFisPhys;
    uint64_t                fCmdTablesPhys;
    uint64_t                fAuxDataPhys;

    IODMACommand           *fDmaCommands[HTPG_MAX_CMD_SLOTS];

    // Timers (attached to controller WorkLoop)
    IOTimerEventSource     *fDebounceTimer;
    IOTimerEventSource     *fProbeTimer;
    uint32_t                fProbeElapsedMs;

    // Attached block device nub
    HTPGBlockStorageDevice *fBlockDevice;

    // Drive identity & capabilities
    uint32_t                fSectorSize;
    uint64_t                fSectorCount;
    uint32_t                fQueueDepth;
    bool                    fNcqEnabled;
    bool                    fIsSSD;
    bool                    fSupportsTRIM;
    bool                    fSupportsDIPM;
    bool                    fSupportsDevSlp;
    bool                    fSupportsWriteCache;
    bool                    fWriteCacheEnabled;
    char                    fModel[44];
    char                    fSerial[24];
    char                    fFirmware[12];
    char                    fPrevSerial[24]; // Used across S3 resume to detect swapped drive

    // Telemetry counters
    uint32_t                fHotPlugCount;
    uint32_t                fCrcErrorCount;
};

#endif /* HTPGAHCIPort_hpp */
