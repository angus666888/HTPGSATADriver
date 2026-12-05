// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Angus. All rights reserved.
// Any derivative work or reference must remain open-source under GPLv3 and retain author attribution.
//
//  HTPGBlockStorageDevice.hpp
//  HTPGSATADriver
//
//  IOBlockStorageDevice subclass exposing each hot-pluggable SATA disk
//  to macOS IOStorageFamily / DiskArbitration with External + Ejectable
//  properties, 32-slot async NCQ, Write Cache control, and native TRIM.
//

#ifndef HTPGBlockStorageDevice_hpp
#define HTPGBlockStorageDevice_hpp

#include <IOKit/storage/IOBlockStorageDevice.h>

class HTPGAHCIPort;

class HTPGBlockStorageDevice : public IOBlockStorageDevice {
    OSDeclareDefaultStructors(HTPGBlockStorageDevice)

public:
    static HTPGBlockStorageDevice *withPort(HTPGAHCIPort *port);

    bool initWithPort(HTPGAHCIPort *port);
    virtual void free() override;
    virtual bool attach(IOService *provider) override;
    virtual void detach(IOService *provider) override;

    void markDetached();
    void publishStorageProperties();

    // IOBlockStorageDevice pure virtual overrides
    virtual IOReturn doAsyncReadWrite(IOMemoryDescriptor  *buffer,
                                      UInt64               block,
                                      UInt64               nblks,
                                      IOStorageAttributes *attributes,
                                      IOStorageCompletion *completion) override;

    virtual IOReturn doEjectMedia() override;
    virtual IOReturn doFormatMedia(UInt64 byteCapacity) override;
    virtual UInt32   doGetFormatCapacities(UInt64 *capacities, UInt32 capacitiesMaxCount) const override;
    virtual IOReturn doLockUnlockMedia(bool doLock) override;
    virtual IOReturn doSynchronizeCache() override;

    virtual char *getVendorString() override;
    virtual char *getProductString() override;
    virtual char *getRevisionString() override;
    virtual char *getAdditionalDeviceInfoString() override;

    virtual IOReturn reportBlockSize(UInt64 *blockSize) override;
    virtual IOReturn reportEjectability(bool *isEjectable) override;
    virtual IOReturn reportLockability(bool *isLockable) override;
    virtual IOReturn reportMaxValidBlock(UInt64 *maxBlock) override;
    virtual IOReturn reportMediaState(bool *mediaPresent, bool *changedState = 0) override;
    virtual IOReturn reportPollRequirements(bool *pollRequired, bool *pollIsExpensive) override;
    virtual IOReturn reportRemovability(bool *isRemovable) override;
    virtual IOReturn reportWriteProtection(bool *isWriteProtected) override;

    // Optional IOBlockStorageDevice overrides (Write Cache & TRIM/Unmap)
    virtual IOReturn getWriteCacheState(bool *enabled) override;
    virtual IOReturn setWriteCacheState(bool enabled) override;
    virtual IOReturn doUnmap(IOBlockStorageDeviceExtent *extents,
                             UInt32                      extentsCount,
                             IOStorageUnmapOptions       options = 0) override;

private:
    HTPGAHCIPort *fPort;
    volatile bool fDetached;
    char          fVendorStr[16];
    char          fProductStr[44];
    char          fRevisionStr[12];
    char          fAdditionalInfo[48];
};

#endif /* HTPGBlockStorageDevice_hpp */
