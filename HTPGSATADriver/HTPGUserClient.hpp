// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Angus. All rights reserved.
// Any derivative work or reference must remain open-source under GPLv3 and retain author attribution.
//
//  HTPGUserClient.hpp
//  HTPGSATADriver
//
//  IOUserClient interface for querying controller/port telemetry,
//  toggling PCI D3hot power-off/on, switching ALPM, and rescanning ports.
//

#ifndef HTPGUserClient_hpp
#define HTPGUserClient_hpp

#include <IOKit/IOUserClient.h>
#include "HTPGAHCIRegs.hpp"

class HTPGSATADriver;

class HTPGUserClient : public IOUserClient {
    OSDeclareDefaultStructors(HTPGUserClient)

public:
    virtual bool initWithTask(task_t owningTask,
                              void  *securityToken,
                              UInt32 type,
                              OSDictionary *properties) override;
    virtual bool start(IOService *provider) override;
    virtual void stop(IOService *provider) override;
    virtual IOReturn clientClose() override;
    virtual IOReturn externalMethod(uint32_t                     selector,
                                    IOExternalMethodArguments   *arguments,
                                    IOExternalMethodDispatch    *dispatch,
                                    OSObject                    *target,
                                    void                        *reference) override;

private:
    static IOReturn sGetControllerStatus(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sGetPortStatus(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sSetControllerPower(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sSetALPM(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sRescanPort(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sEjectPort(OSObject *target, void *ref, IOExternalMethodArguments *args);
    static IOReturn sSetASPM(OSObject *target, void *ref, IOExternalMethodArguments *args);

    HTPGSATADriver *fDriver;
    task_t          fTask;
};

#endif /* HTPGUserClient_hpp */
