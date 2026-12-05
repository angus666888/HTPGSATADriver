// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Angus. All rights reserved.
// Any derivative work or reference must remain open-source under GPLv3 and retain author attribution.
//
//  HTPGBlockStorageDevice.cpp
//  HTPGSATADriver
//

#include "HTPGBlockStorageDevice.hpp"
#include "HTPGAHCIPort.hpp"
#include "HTPGAHCIRegs.hpp"

#include <IOKit/IOLib.h>
#include <IOKit/storage/IOStorageProtocolCharacteristics.h>
#include <IOKit/storage/IOStorageDeviceCharacteristics.h>
#include <IOKit/storage/IOBlockStorageDriver.h>
#include <IOKit/IOKitKeys.h>

#ifndef kIOMaximumBlockCountReadKey
#define kIOMaximumBlockCountReadKey             "IOMaximumBlockCountRead"
#endif
#ifndef kIOMaximumBlockCountWriteKey
#define kIOMaximumBlockCountWriteKey            "IOMaximumBlockCountWrite"
#endif
#ifndef kIOMaximumByteCountReadKey
#define kIOMaximumByteCountReadKey              "IOMaximumByteCountRead"
#endif
#ifndef kIOMaximumByteCountWriteKey
#define kIOMaximumByteCountWriteKey             "IOMaximumByteCountWrite"
#endif
#ifndef kIOMaximumSegmentCountReadKey
#define kIOMaximumSegmentCountReadKey           "IOMaximumSegmentCountRead"
#endif
#ifndef kIOMaximumSegmentCountWriteKey
#define kIOMaximumSegmentCountWriteKey          "IOMaximumSegmentCountWrite"
#endif
#ifndef kIOMaximumSegmentByteCountReadKey
#define kIOMaximumSegmentByteCountReadKey       "IOMaximumSegmentByteCountRead"
#endif
#ifndef kIOMaximumSegmentByteCountWriteKey
#define kIOMaximumSegmentByteCountWriteKey      "IOMaximumSegmentByteCountWrite"
#endif
#ifndef kIOMaximumSegmentAddressableBitCountKey
#define kIOMaximumSegmentAddressableBitCountKey "IOMaximumSegmentAddressableBitCount"
#endif
#ifndef kIOMinimumSegmentAlignmentByteCountKey
#define kIOMinimumSegmentAlignmentByteCountKey  "IOMinimumSegmentAlignmentByteCount"
#endif
#include <string.h>

#define super IOBlockStorageDevice
OSDefineMetaClassAndStructors(HTPGBlockStorageDevice, IOBlockStorageDevice)

HTPGBlockStorageDevice *HTPGBlockStorageDevice::withPort(HTPGAHCIPort *port) {
    HTPGBlockStorageDevice *dev = new HTPGBlockStorageDevice;
    if (dev && !dev->initWithPort(port)) {
        dev->release();
        return nullptr;
    }
    return dev;
}

bool HTPGBlockStorageDevice::initWithPort(HTPGAHCIPort *port) {
    if (!port || !super::init(nullptr)) {
        return false;
    }

    fPort     = port;
    fDetached = false;

    strlcpy(fVendorStr,   "SATA",             sizeof(fVendorStr));
    strlcpy(fProductStr,  port->getModel(),   sizeof(fProductStr));
    strlcpy(fRevisionStr, port->getFirmware(), sizeof(fRevisionStr));
    snprintf(fAdditionalInfo, sizeof(fAdditionalInfo),
             "eSATA HotPlug Port %u", port->getPortIndex());

    if (fProductStr[0] == '\0') {
        strlcpy(fProductStr, "SATA Disk", sizeof(fProductStr));
    }

    return true;
}

void HTPGBlockStorageDevice::free() {
    fPort = nullptr;
    super::free();
}

bool HTPGBlockStorageDevice::attach(IOService *provider) {
    return super::attach(provider);
}

void HTPGBlockStorageDevice::detach(IOService *provider) {
    fDetached = true;
    super::detach(provider);
}

void HTPGBlockStorageDevice::markDetached() {
    fDetached = true;
}

void HTPGBlockStorageDevice::publishStorageProperties() {
    if (!fPort) {
        return;
    }

    // Protocol Characteristics: SATA + External (enables orange external icon & Finder Eject)
    OSDictionary *protoDict = OSDictionary::withCapacity(4);
    if (protoDict) {
        OSString *interconnect = OSString::withCString(kIOPropertyPhysicalInterconnectTypeSerialATA);
        OSString *location     = OSString::withCString(kIOPropertyExternalKey);
        if (interconnect) {
            protoDict->setObject(kIOPropertyPhysicalInterconnectTypeKey, interconnect);
            interconnect->release();
        }
        if (location) {
            protoDict->setObject(kIOPropertyPhysicalInterconnectLocationKey, location);
            location->release();
        }
        setProperty(kIOPropertyProtocolCharacteristicsKey, protoDict);
        protoDict->release();
    }

    // Device Characteristics: Product, Revision, Serial, Medium Type (SSD vs HDD)
    OSDictionary *devDict = OSDictionary::withCapacity(6);
    if (devDict) {
        OSString *prod = OSString::withCString(fProductStr);
        OSString *rev  = OSString::withCString(fRevisionStr);
        OSString *sn   = OSString::withCString(fPort->getSerial());
        OSString *med  = OSString::withCString(fPort->isSSD()
                                               ? kIOPropertyMediumTypeSolidStateKey
                                               : kIOPropertyMediumTypeRotationalKey);
        if (prod) {
            devDict->setObject(kIOPropertyProductNameKey, prod);
            prod->release();
        }
        if (rev) {
            devDict->setObject(kIOPropertyProductRevisionLevelKey, rev);
            rev->release();
        }
        if (sn) {
            devDict->setObject(kIOPropertyProductSerialNumberKey, sn);
            sn->release();
        }
        if (med) {
            devDict->setObject(kIOPropertyMediumTypeKey, med);
            med->release();
        }
        setProperty(kIOPropertyDeviceCharacteristicsKey, devDict);
        devDict->release();
    }

    // Transfer & DMA limits for IOBlockStorageDriver
    const uint64_t maxBlocks = 2048ULL; // 1MB per I/O request (fits well within 128 PRDTs)
    const uint64_t maxBytes  = maxBlocks * static_cast<uint64_t>(fPort->getSectorSize());

    setProperty(kIOMaximumBlockCountReadKey,              maxBlocks, 64);
    setProperty(kIOMaximumBlockCountWriteKey,             maxBlocks, 64);
    setProperty(kIOMaximumByteCountReadKey,               maxBytes,  64);
    setProperty(kIOMaximumByteCountWriteKey,              maxBytes,  64);
    setProperty(kIOMaximumSegmentCountReadKey,            static_cast<uint64_t>(fPort->getMaxSegmentCount()), 64);
    setProperty(kIOMaximumSegmentCountWriteKey,           static_cast<uint64_t>(fPort->getMaxSegmentCount()), 64);
    setProperty(kIOMaximumSegmentByteCountReadKey,        4ULL * 1024ULL * 1024ULL, 64);
    setProperty(kIOMaximumSegmentByteCountWriteKey,       4ULL * 1024ULL * 1024ULL, 64);
    setProperty(kIOMaximumSegmentAddressableBitCountKey,  64ULL, 64);
    setProperty(kIOMinimumSegmentAlignmentByteCountKey,   2ULL,  64);

    // Expose native TRIM/Unmap capability for SSDs
    if (fPort->supportsTRIM()) {
        OSDictionary *features = OSDictionary::withCapacity(2);
        if (features) {
            features->setObject("Unmap", kOSBooleanTrue);
            setProperty("IOStorageFeatures", features);
            features->release();
        }
    }
}

#pragma mark - IOBlockStorageDevice Overrides

IOReturn HTPGBlockStorageDevice::doAsyncReadWrite(IOMemoryDescriptor  *buffer,
                                                  UInt64               block,
                                                  UInt64               nblks,
                                                  IOStorageAttributes *attributes,
                                                  IOStorageCompletion *completion) {
    if (fDetached || !fPort) {
        IOStorage::complete(completion, kIOReturnNotAttached, 0);
        return kIOReturnSuccess;
    }
    return fPort->submitAsyncReadWrite(buffer, block, nblks, attributes, completion);
}

IOReturn HTPGBlockStorageDevice::doEjectMedia() {
    if (fDetached || !fPort) {
        return kIOReturnNotAttached;
    }
    fPort->flushCache();
    fPort->standbyImmediate();
    return kIOReturnSuccess;
}

IOReturn HTPGBlockStorageDevice::doFormatMedia(UInt64 byteCapacity) {
    (void)byteCapacity;
    return kIOReturnUnsupported;
}

UInt32 HTPGBlockStorageDevice::doGetFormatCapacities(UInt64 *capacities,
                                                     UInt32  capacitiesMaxCount) const {
    if (!fPort || fDetached) {
        return 0;
    }
    if (capacities && capacitiesMaxCount > 0) {
        capacities[0] = fPort->getSectorCount() * static_cast<uint64_t>(fPort->getSectorSize());
    }
    return 1;
}

IOReturn HTPGBlockStorageDevice::doLockUnlockMedia(bool doLock) {
    (void)doLock;
    return kIOReturnUnsupported;
}

IOReturn HTPGBlockStorageDevice::doSynchronizeCache() {
    if (fDetached || !fPort) {
        return kIOReturnNotAttached;
    }
    return fPort->flushCache();
}

char *HTPGBlockStorageDevice::getVendorString() {
    return fVendorStr;
}

char *HTPGBlockStorageDevice::getProductString() {
    return fProductStr;
}

char *HTPGBlockStorageDevice::getRevisionString() {
    return fRevisionStr;
}

char *HTPGBlockStorageDevice::getAdditionalDeviceInfoString() {
    return fAdditionalInfo;
}

IOReturn HTPGBlockStorageDevice::reportBlockSize(UInt64 *blockSize) {
    if (!blockSize) {
        return kIOReturnBadArgument;
    }
    if (fDetached || !fPort) {
        return kIOReturnNotAttached;
    }
    *blockSize = fPort->getSectorSize();
    return kIOReturnSuccess;
}

IOReturn HTPGBlockStorageDevice::reportEjectability(bool *isEjectable) {
    if (!isEjectable) {
        return kIOReturnBadArgument;
    }
    *isEjectable = true;
    return kIOReturnSuccess;
}

IOReturn HTPGBlockStorageDevice::reportLockability(bool *isLockable) {
    if (!isLockable) {
        return kIOReturnBadArgument;
    }
    *isLockable = false;
    return kIOReturnSuccess;
}

IOReturn HTPGBlockStorageDevice::reportMaxValidBlock(UInt64 *maxBlock) {
    if (!maxBlock) {
        return kIOReturnBadArgument;
    }
    if (fDetached || !fPort || fPort->getSectorCount() == 0) {
        return kIOReturnNotAttached;
    }
    *maxBlock = fPort->getSectorCount() - 1ULL;
    return kIOReturnSuccess;
}

IOReturn HTPGBlockStorageDevice::reportMediaState(bool *mediaPresent, bool *changedState) {
    if (!mediaPresent) {
        return kIOReturnBadArgument;
    }
    *mediaPresent = (!fDetached && fPort != nullptr && fPort->isOnline());
    if (changedState) {
        *changedState = false;
    }
    return kIOReturnSuccess;
}

IOReturn HTPGBlockStorageDevice::reportPollRequirements(bool *pollRequired, bool *pollIsExpensive) {
    if (!pollRequired || !pollIsExpensive) {
        return kIOReturnBadArgument;
    }
    *pollRequired    = false;
    *pollIsExpensive = false;
    return kIOReturnSuccess;
}

IOReturn HTPGBlockStorageDevice::reportRemovability(bool *isRemovable) {
    if (!isRemovable) {
        return kIOReturnBadArgument;
    }
    // External + Ejectable = true, Removable = false gives native external disk behavior
    // (supports APFS, Time Machine, Finder Eject, and orange external icon)
    *isRemovable = false;
    return kIOReturnSuccess;
}

IOReturn HTPGBlockStorageDevice::reportWriteProtection(bool *isWriteProtected) {
    if (!isWriteProtected) {
        return kIOReturnBadArgument;
    }
    *isWriteProtected = false;
    return kIOReturnSuccess;
}

IOReturn HTPGBlockStorageDevice::getWriteCacheState(bool *enabled) {
    if (!enabled) {
        return kIOReturnBadArgument;
    }
    if (fDetached || !fPort) {
        return kIOReturnNotAttached;
    }
    *enabled = fPort->isWriteCacheEnabled();
    return kIOReturnSuccess;
}

IOReturn HTPGBlockStorageDevice::setWriteCacheState(bool enabled) {
    if (fDetached || !fPort) {
        return kIOReturnNotAttached;
    }
    return fPort->setWriteCache(enabled);
}

IOReturn HTPGBlockStorageDevice::doUnmap(IOBlockStorageDeviceExtent *extents,
                                         UInt32                      extentsCount,
                                         IOStorageUnmapOptions       options) {
    (void)options;
    if (fDetached || !fPort) {
        return kIOReturnNotAttached;
    }
    return fPort->unmapExtents(extents, extentsCount);
}
