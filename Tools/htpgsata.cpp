// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Angus. All rights reserved.
// Any derivative work or reference must remain open-source under GPLv3 and retain author attribution.
//
//  htpgsata.cpp
//  HTPGSATADriver User-Space Control Utility
//
//  Build:
//    clang++ -std=c++17 -O2 -Wall -Wextra -framework IOKit -framework CoreFoundation \
//      Tools/htpgsata.cpp -o htpgsata
//

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "../HTPGSATADriver/HTPGAHCIRegs.hpp"

static const char *portStateName(uint32_t state) {
    switch (state) {
        case kHTPGPortStateDisabled:   return "DISABLED";
        case kHTPGPortStateEmpty:      return "EMPTY";
        case kHTPGPortStateDebouncing: return "DEBOUNCE";
        case kHTPGPortStateProbing:    return "PROBING";
        case kHTPGPortStateOnline:     return "ONLINE";
        case kHTPGPortStateDetaching:  return "DETACH";
        default:                       return "UNKNOWN";
    }
}

static const char *speedName(uint8_t spd) {
    switch (spd) {
        case 1:  return "1.5Gbps";
        case 2:  return "3.0Gbps";
        case 3:  return "6.0Gbps";
        default: return "-";
    }
}

static const char *aspmName(uint8_t mode) {
    switch (mode) {
        case 0:  return "OFF";
        case 1:  return "L0s";
        case 2:  return "L1";
        case 3:  return "L0s+L1";
        default: return "N/A";
    }
}

static const char *ipmName(uint8_t ipm) {
    switch (ipm) {
        case 1:  return "Active";
        case 2:  return "Partial";
        case 6:  return "Slumber";
        case 8:  return "DevSlp";
        default: return "-";
    }
}

static std::vector<io_service_t> findControllers() {
    std::vector<io_service_t> list;
    CFMutableDictionaryRef match = IOServiceMatching("HTPGSATADriver");
    if (!match) {
        return list;
    }

    io_iterator_t iter = 0;
    mach_port_t masterPort = 0;
#if defined(MAC_OS_VERSION_12_0) && MAC_OS_X_VERSION_MIN_REQUIRED >= MAC_OS_VERSION_12_0
    masterPort = kIOMainPortDefault;
#else
    masterPort = kIOMasterPortDefault;
#endif
    if (IOServiceGetMatchingServices(masterPort, match, &iter) == KERN_SUCCESS) {
        io_service_t svc;
        while ((svc = IOIteratorNext(iter)) != 0) {
            list.push_back(svc);
        }
        IOObjectRelease(iter);
    }
    return list;
}

static void releaseControllers(std::vector<io_service_t> &list) {
    for (io_service_t svc : list) {
        IOObjectRelease(svc);
    }
    list.clear();
}

static int cmdStatus(const std::vector<io_service_t> &ctrls) {
    if (ctrls.empty()) {
        std::printf("No HTPGSATADriver controllers found.\n");
        return 1;
    }

    for (size_t idx = 0; idx < ctrls.size(); ++idx) {
        io_connect_t conn = 0;
        kern_return_t kr = IOServiceOpen(ctrls[idx], mach_task_self(), 0, &conn);
        if (kr != KERN_SUCCESS) {
            std::fprintf(stderr, "[%zu] Failed to open UserClient (0x%x)\n", idx, kr);
            continue;
        }

        HTPGControllerStatus cst{};
        size_t outSize = sizeof(cst);
        kr = IOConnectCallStructMethod(conn, kHTPGSelectorGetControllerStatus, nullptr, 0, &cst, &outSize);
        if (kr != KERN_SUCCESS) {
            std::fprintf(stderr, "[%zu] Failed to query controller status (0x%x)\n", idx, kr);
            IOServiceClose(conn);
            continue;
        }

        std::printf("Controller [%zu]: %s  (PCI %02x:%02x.%u, %04x:%04x)\n",
                    idx, cst.locationName, cst.pciBus, cst.pciDevice, cst.pciFunction,
                    cst.vendorID, cst.deviceID);
        std::printf("  Power: %s (BootDefault: %s) | ASPM: %s | ALPM: %s | DevSlp: %s\n",
                    cst.powerState ? "D0 (ON)" : "D3hot (OFF)",
                    cst.defaultPowerOff ? "OFF" : "ON",
                    aspmName(cst.aspmActiveMode),
                    cst.alpmEnabled ? "ON" : "OFF",
                    cst.devSlpEnabled ? "ON" : "OFF");
        std::printf("  AHCI %x.%x.%x | Slots: %u | 64-bit: %s | NCQ: %s\n",
                    (cst.ahciVersion >> 16) & 0xFFFFU,
                    (cst.ahciVersion >> 8) & 0xFFU,
                    cst.ahciVersion & 0xFFU,
                    cst.maxSlots,
                    cst.supports64Bit ? "Yes" : "No",
                    cst.supportsNCQ ? "Yes" : "No");
        std::printf("  PI=0x%08x  EnabledMask=0x%08x  OnlineMask=0x%08x\n",
                    cst.portsImplemented, cst.enabledPortMask, cst.activeOnlinePorts);

        for (uint32_t p = 0; p < HTPG_MAX_PORTS; ++p) {
            if ((cst.portsImplemented & (1U << p)) == 0) {
                continue;
            }
            uint64_t inPort = p;
            HTPGPortStatus pst{};
            size_t pSize = sizeof(pst);
            kr = IOConnectCallMethod(conn, kHTPGSelectorGetPortStatus,
                                     &inPort, 1, nullptr, 0,
                                     nullptr, nullptr, &pst, &pSize);
            if (kr != KERN_SUCCESS) {
                continue;
            }
            if (pst.state == kHTPGPortStateOnline) {
                const uint64_t sizeMB = (pst.sectorCount * pst.sectorSize) / (1024ULL * 1024ULL);
                std::printf("  Port %-2u (Mask 0x%02x): %-8s | %-7s | IPM:%-7s | %s (%llu MB, SN:%s, %s, NCQ:%u, TRIM:%s, HotPlugs:%u, CRC:%u)\n",
                            p, (1U << p), portStateName(pst.state), speedName(pst.spd), ipmName(pst.ipm),
                            pst.model, sizeMB, pst.serial,
                            pst.isSSD ? "SSD" : "HDD",
                            pst.ncqDepth,
                            pst.supportsTRIM ? "Yes" : "No",
                            pst.hotPlugCount, pst.crcErrorCount);
            } else {
                std::printf("  Port %-2u (Mask 0x%02x): %-8s | DET:%u | IPM:%-7s | HotPlugs:%u | CRC:%u\n",
                            p, (1U << p), portStateName(pst.state), pst.det, ipmName(pst.ipm),
                            pst.hotPlugCount, pst.crcErrorCount);
            }
        }

        IOServiceClose(conn);
    }
    return 0;
}

static void printUsage(const char *prog) {
    std::printf("HTPGSATADriver Control Utility (v%s)\n", HTPG_DRIVER_VERSION_STRING);
    std::printf("Usage:\n");
    std::printf("  %s status                        Show all controllers and port status\n", prog);
    std::printf("  %s off [ctrl_idx] [--force]      Power off controller to PCI D3hot (0W, requires sudo)\n", prog);
    std::printf("  %s on  [ctrl_idx]                Wake controller from PCI D3hot to D0 (requires sudo)\n", prog);
    std::printf("  %s alpm <on|off> [ctrl_idx]      Toggle HIPM/DIPM Slumber power saving (requires sudo)\n", prog);
    std::printf("  %s aspm <on|off> [ctrl_idx]      Toggle native PCIe ASPM L0s/L1 + CLKREQ# (requires sudo)\n", prog);
    std::printf("  %s rescan [ctrl_idx] [port|all]  Trigger port rescan\n", prog);
    std::printf("  %s eject <ctrl_idx> <port>       Flush, standby, and detach port (requires sudo)\n", prog);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        printUsage(argv[0]);
        return 1;
    }

    std::vector<io_service_t> ctrls = findControllers();
    const char *cmd = argv[1];
    int rc = 0;

    if (std::strcmp(cmd, "status") == 0) {
        rc = cmdStatus(ctrls);
    } else if (std::strcmp(cmd, "off") == 0 || std::strcmp(cmd, "on") == 0) {
        const bool powerOn = (std::strcmp(cmd, "on") == 0);
        size_t idx = 0;
        bool force = false;
        for (int i = 2; i < argc; ++i) {
            if (std::strcmp(argv[i], "--force") == 0) {
                force = true;
            } else {
                idx = static_cast<size_t>(std::strtoul(argv[i], nullptr, 0));
            }
        }
        if (idx >= ctrls.size()) {
            std::fprintf(stderr, "Controller index %zu out of range (found %zu)\n", idx, ctrls.size());
            rc = 1;
        } else {
            io_connect_t conn = 0;
            kern_return_t kr = IOServiceOpen(ctrls[idx], mach_task_self(), 0, &conn);
            if (kr != KERN_SUCCESS) {
                std::fprintf(stderr, "IOServiceOpen failed: 0x%x\n", kr);
                rc = 1;
            } else {
                uint64_t args[2] = { powerOn ? 1ULL : 0ULL, force ? 1ULL : 0ULL };
                kr = IOConnectCallScalarMethod(conn, kHTPGSelectorSetControllerPower, args, 2, nullptr, nullptr);
                if (kr == kIOReturnBusy) {
                    std::fprintf(stderr, "Refused: controller [%zu] still has an online disk. Eject it first or pass --force.\n", idx);
                    rc = 1;
                } else if (kr == kIOReturnNotPrivileged) {
                    std::fprintf(stderr, "Permission denied: run with sudo.\n");
                    rc = 1;
                } else if (kr != KERN_SUCCESS) {
                    std::fprintf(stderr, "SetControllerPower failed: 0x%x\n", kr);
                    rc = 1;
                } else {
                    std::printf("Controller [%zu] switched to %s.\n", idx, powerOn ? "D0 (ON)" : "D3hot (OFF)");
                }
                IOServiceClose(conn);
            }
        }
    } else if (std::strcmp(cmd, "alpm") == 0 && argc >= 3) {
        const bool enable = (std::strcmp(argv[2], "on") == 0);
        const size_t idx  = (argc >= 4) ? static_cast<size_t>(std::strtoul(argv[3], nullptr, 0)) : 0;
        if (idx >= ctrls.size()) {
            std::fprintf(stderr, "Controller index %zu out of range\n", idx);
            rc = 1;
        } else {
            io_connect_t conn = 0;
            if (IOServiceOpen(ctrls[idx], mach_task_self(), 0, &conn) == KERN_SUCCESS) {
                uint64_t val = enable ? 1ULL : 0ULL;
                kern_return_t kr = IOConnectCallScalarMethod(conn, kHTPGSelectorSetALPM, &val, 1, nullptr, nullptr);
                if (kr != KERN_SUCCESS) {
                    std::fprintf(stderr, "SetALPM failed: 0x%x (try sudo)\n", kr);
                    rc = 1;
                } else {
                    std::printf("Controller [%zu] ALPM set to %s.\n", idx, enable ? "ON" : "OFF");
                }
                IOServiceClose(conn);
            }
        }
    } else if (std::strcmp(cmd, "aspm") == 0 && argc >= 3) {
        const bool enable = (std::strcmp(argv[2], "on") == 0);
        const size_t idx  = (argc >= 4) ? static_cast<size_t>(std::strtoul(argv[3], nullptr, 0)) : 0;
        if (idx >= ctrls.size()) {
            std::fprintf(stderr, "Controller index %zu out of range\n", idx);
            rc = 1;
        } else {
            io_connect_t conn = 0;
            if (IOServiceOpen(ctrls[idx], mach_task_self(), 0, &conn) == KERN_SUCCESS) {
                uint64_t val = enable ? 1ULL : 0ULL;
                kern_return_t kr = IOConnectCallScalarMethod(conn, kHTPGSelectorSetASPM, &val, 1, nullptr, nullptr);
                if (kr != KERN_SUCCESS) {
                    std::fprintf(stderr, "SetASPM failed: 0x%x (try sudo)\n", kr);
                    rc = 1;
                } else {
                    std::printf("Controller [%zu] ASPM set to %s.\n", idx, enable ? "ON" : "OFF");
                }
                IOServiceClose(conn);
            }
        }
    } else if (std::strcmp(cmd, "rescan") == 0) {
        const size_t idx = (argc >= 3) ? static_cast<size_t>(std::strtoul(argv[2], nullptr, 0)) : 0;
        uint64_t port = 0xFF;
        if (argc >= 4 && std::strcmp(argv[3], "all") != 0) {
            port = std::strtoull(argv[3], nullptr, 0);
        }
        if (idx >= ctrls.size()) {
            std::fprintf(stderr, "Controller index %zu out of range\n", idx);
            rc = 1;
        } else {
            io_connect_t conn = 0;
            if (IOServiceOpen(ctrls[idx], mach_task_self(), 0, &conn) == KERN_SUCCESS) {
                kern_return_t kr = IOConnectCallScalarMethod(conn, kHTPGSelectorRescanPort, &port, 1, nullptr, nullptr);
                if (kr != KERN_SUCCESS) {
                    std::fprintf(stderr, "Rescan failed: 0x%x\n", kr);
                    rc = 1;
                } else {
                    std::printf("Rescan triggered on controller [%zu].\n", idx);
                }
                IOServiceClose(conn);
            }
        }
    } else if (std::strcmp(cmd, "eject") == 0 && argc >= 4) {
        const size_t idx = static_cast<size_t>(std::strtoul(argv[2], nullptr, 0));
        const uint64_t port = std::strtoull(argv[3], nullptr, 0);
        if (idx >= ctrls.size()) {
            std::fprintf(stderr, "Controller index %zu out of range\n", idx);
            rc = 1;
        } else {
            io_connect_t conn = 0;
            if (IOServiceOpen(ctrls[idx], mach_task_self(), 0, &conn) == KERN_SUCCESS) {
                kern_return_t kr = IOConnectCallScalarMethod(conn, kHTPGSelectorEjectPort, &port, 1, nullptr, nullptr);
                if (kr != KERN_SUCCESS) {
                    std::fprintf(stderr, "Eject failed: 0x%x (try sudo)\n", kr);
                    rc = 1;
                } else {
                    std::printf("Port %llu on controller [%zu] ejected.\n", port, idx);
                }
                IOServiceClose(conn);
            }
        }
    } else {
        printUsage(argv[0]);
        rc = 1;
    }

    releaseControllers(ctrls);
    return rc;
}
