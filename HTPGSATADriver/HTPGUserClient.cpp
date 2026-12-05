// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Angus. All rights reserved.
// Any derivative work or reference must remain open-source under GPLv3 and retain author attribution.
//
//  HTPGUserClient.cpp
//  HTPGSATADriver
//

#include "HTPGUserClient.hpp"
#include "HTPGSATADriver.hpp"

#include <IOKit/IOLib.h>

#define super IOUserClient
OSDefineMetaClassAndStructors(HTPGUserClient, IOUserClient)

bool HTPGUserClient::initWithTask(task_t        owningTask,
                                  void         *securityToken,
                                  UInt32        type,
                                  OSDictionary *properties) {
    if (!super::initWithTask(owningTask, securityToken, type, properties)) {
        return false;
    }
    fTask   = owningTask;
    fDriver = nullptr;
    return true;
}

bool HTPGUserClient::start(IOService *provider) {
    if (!super::start(provider)) {
        return false;
    }
    fDriver = OSDynamicCast(HTPGSATADriver, provider);
    if (!fDriver) {
        return false;
    }
    return true;
}

void HTPGUserClient::stop(IOService *provider) {
    fDriver = nullptr;
    super::stop(provider);
}

IOReturn HTPGUserClient::clientClose() {
    if (!isInactive()) {
        terminate();
    }
    return kIOReturnSuccess;
}

IOReturn HTPGUserClient::externalMethod(uint32_t                   selector,
                                        IOExternalMethodArguments *arguments,
                                        IOExternalMethodDispatch  *dispatch,
                                        OSObject                  *target,
                                        void                      *reference) {
    static const IOExternalMethodDispatch sMethods[kHTPGSelectorCount] = {
        // kHTPGSelectorGetControllerStatus
        { &HTPGUserClient::sGetControllerStatus, 0, 0, 0, sizeof(HTPGControllerStatus) },
        // kHTPGSelectorGetPortStatus (scalar in: portIndex)
        { &HTPGUserClient::sGetPortStatus,       1, 0, 0, sizeof(HTPGPortStatus) },
        // kHTPGSelectorSetControllerPower (scalar in: powerOn [0/1], force [0/1])
        { &HTPGUserClient::sSetControllerPower,  2, 0, 0, 0 },
        // kHTPGSelectorSetALPM (scalar in: enable [0/1])
        { &HTPGUserClient::sSetALPM,             1, 0, 0, 0 },
        // kHTPGSelectorRescanPort (scalar in: portIndex or 0xFF for all)
        { &HTPGUserClient::sRescanPort,          1, 0, 0, 0 },
        // kHTPGSelectorEjectPort (scalar in: portIndex)
        { &HTPGUserClient::sEjectPort,           1, 0, 0, 0 },
        // kHTPGSelectorSetASPM (scalar in: enable [0/1])
        { &HTPGUserClient::sSetASPM,             1, 0, 0, 0 },
    };

    if (selector >= kHTPGSelectorCount) {
        return kIOReturnUnsupported;
    }

    return super::externalMethod(selector,
                                 arguments,
                                 const_cast<IOExternalMethodDispatch *>(&sMethods[selector]),
                                 this,
                                 nullptr);
}

IOReturn HTPGUserClient::sGetControllerStatus(OSObject *target, void *ref, IOExternalMethodArguments *args) {
    (void)ref;
    HTPGUserClient *client = OSDynamicCast(HTPGUserClient, target);
    if (!client || !client->fDriver || !args || !args->structureOutput) {
        return kIOReturnBadArgument;
    }
    if (args->structureOutputSize < sizeof(HTPGControllerStatus)) {
        return kIOReturnBadArgument;
    }
    args->structureOutputSize = sizeof(HTPGControllerStatus);
    return client->fDriver->getControllerStatus(
        reinterpret_cast<HTPGControllerStatus *>(args->structureOutput));
}

IOReturn HTPGUserClient::sGetPortStatus(OSObject *target, void *ref, IOExternalMethodArguments *args) {
    (void)ref;
    HTPGUserClient *client = OSDynamicCast(HTPGUserClient, target);
    if (!client || !client->fDriver || !args || !args->structureOutput || args->scalarInputCount < 1) {
        return kIOReturnBadArgument;
    }
    if (args->structureOutputSize < sizeof(HTPGPortStatus)) {
        return kIOReturnBadArgument;
    }
    args->structureOutputSize = sizeof(HTPGPortStatus);
    const uint32_t portIndex = static_cast<uint32_t>(args->scalarInput[0]);
    return client->fDriver->getPortStatus(
        portIndex,
        reinterpret_cast<HTPGPortStatus *>(args->structureOutput));
}

IOReturn HTPGUserClient::sSetControllerPower(OSObject *target, void *ref, IOExternalMethodArguments *args) {
    (void)ref;
    HTPGUserClient *client = OSDynamicCast(HTPGUserClient, target);
    if (!client || !client->fDriver || !args || args->scalarInputCount < 2) {
        return kIOReturnBadArgument;
    }
    if (IOUserClient::clientHasPrivilege(client->fTask, kIOClientPrivilegeAdministrator) != kIOReturnSuccess) {
        return kIOReturnNotPrivileged;
    }
    const bool powerOn = (args->scalarInput[0] != 0);
    const bool force   = (args->scalarInput[1] != 0);
    return client->fDriver->setManualPowerState(powerOn, force);
}

IOReturn HTPGUserClient::sSetALPM(OSObject *target, void *ref, IOExternalMethodArguments *args) {
    (void)ref;
    HTPGUserClient *client = OSDynamicCast(HTPGUserClient, target);
    if (!client || !client->fDriver || !args || args->scalarInputCount < 1) {
        return kIOReturnBadArgument;
    }
    if (IOUserClient::clientHasPrivilege(client->fTask, kIOClientPrivilegeAdministrator) != kIOReturnSuccess) {
        return kIOReturnNotPrivileged;
    }
    return client->fDriver->setALPMRuntime(args->scalarInput[0] != 0);
}

IOReturn HTPGUserClient::sRescanPort(OSObject *target, void *ref, IOExternalMethodArguments *args) {
    (void)ref;
    HTPGUserClient *client = OSDynamicCast(HTPGUserClient, target);
    if (!client || !client->fDriver || !args || args->scalarInputCount < 1) {
        return kIOReturnBadArgument;
    }
    return client->fDriver->rescanPort(static_cast<uint32_t>(args->scalarInput[0]));
}

IOReturn HTPGUserClient::sEjectPort(OSObject *target, void *ref, IOExternalMethodArguments *args) {
    (void)ref;
    HTPGUserClient *client = OSDynamicCast(HTPGUserClient, target);
    if (!client || !client->fDriver || !args || args->scalarInputCount < 1) {
        return kIOReturnBadArgument;
    }
    if (IOUserClient::clientHasPrivilege(client->fTask, kIOClientPrivilegeAdministrator) != kIOReturnSuccess) {
        return kIOReturnNotPrivileged;
    }
    return client->fDriver->ejectPort(static_cast<uint32_t>(args->scalarInput[0]));
}

IOReturn HTPGUserClient::sSetASPM(OSObject *target, void *ref, IOExternalMethodArguments *args) {
    (void)ref;
    HTPGUserClient *client = OSDynamicCast(HTPGUserClient, target);
    if (!client || !client->fDriver || !args || args->scalarInputCount < 1) {
        return kIOReturnBadArgument;
    }
    if (IOUserClient::clientHasPrivilege(client->fTask, kIOClientPrivilegeAdministrator) != kIOReturnSuccess) {
        return kIOReturnNotPrivileged;
    }
    return client->fDriver->setASPMRuntime(args->scalarInput[0] != 0);
}
