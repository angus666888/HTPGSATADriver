# HTPGSATADriver

> **Clean-Room macOS AHCI 1.3.1 热插拔 SATA / eSATA 驱动与能源管理工具**  
> **Author / 作者**: Angus  
> **License / 开源协议**: GNU General Public License v3.0 (GPL-3.0-only, 强制开源 + 强制署名)

`HTPGSATADriver` 是一个 100% 从零编写的 macOS 内核扩展（`.kext`）及配套用户态控制工具（`htpgsata`），用于解决 macOS 原生 `AppleAHCIPort` 在 Intel PCH、第三方 PCIe SATA/eSATA 控制器上**不支持真正热插拔、盲拔假死、无法关闭闲置控制器功耗**的问题。

驱动完全不依赖 `IOAHCIFamily`，仅依赖基础内核 KPI（`IOPCIFamily` + `IOStorageFamily`），开箱支持 **macOS 11.5 (Big Sur) ～ macOS 26.5+ (Tahoe)** 全系列。

---

## 核心特性

- **原生热插拔与盲拔防卡死（Surprise Removal）**
  - 纯 MSI 中断驱动（`PRCS` / `PCS`），**零定时轮询**，不打断 Intel CPU Package C8/C10 深度休眠。
  - 400ms 硬件去抖 + 异步 `COMRESET` / `IDENTIFY DEVICE`（兼容 2.5" 机械盘起转），插入后自动显示橙色外置盘图标并支持 Finder 安全弹出。
  - 异常盲拔时立即停机并把所有在途 NCQ 请求以 `kIOReturnNotAttached` 回调上层，彻底杜绝 APFS / Finder 超时卡死或内核崩溃。
- **满血 SATA III 6Gbps 性能**
  - 64-bit 零拷贝 DMA（`IODMACommand::gen64IOVMSegments`），预分配 32-slot Command Table（128 PRDT/slot），无热路径内存分配。
  - 32 深度异步 NCQ（`READ/WRITE FPDMA QUEUED`）、Write Cache 控制、原生 SSD TRIM（`doUnmap` -> `ATA DSM TRIM`）。
- **笔记本级能源管理**
  - **原生 PCIe ASPM**：自动探测 PCIe Link Capabilities 并开启 L0s/L1 + CLKREQ#（对无 PCIe Link Cap 的 PCH 内置设备自动安全跳过）。
  - **AHCI 链路省电**：默认开启 HIPM/DIPM（Partial / Slumber）及 DevSlp（主控与硬盘均支持时）。
  - **类 USB 定制的端口掩码**：默认全端口开启方便探测，确认实际引出端口后关闭其余未用空口 PHY（`PxSCTL.DET = 4`）。
  - **默认关闭 + 单次启动动态开关**：支持在 `Info.plist` 或 OpenCore `DeviceProperties` 中将指定 SATA 控制器设为**开机默认进入 PCI D3hot（0W）**，在单次启动内随时通过 `htpgsata on/off` 按需唤醒或关闭。
  - **S3 / S0ix 睡眠无缝衔接**：合盖睡眠自动切入 D3，唤醒后自动比对硬盘序列号（睡眠期间插盘、拔盘、换盘均可自动识别处理）。
- **多控制器隔离**
  - 每个 PCI AHCI 控制器独立实例化，支持双/多 SATA 控制器分别配置端口掩码、默认开关或单独禁用接管。

---

## 系统兼容性

| macOS 版本 | 支持状态 | 说明 |
| :--- | :--- | :--- |
| macOS 26.x (Tahoe) | 已验证 | Xcode 26.5 SDK 编译验证通过 |
| macOS 12 ～ 15 (Monterey ～ Sequoia) | 支持 | 零 `IOAHCIFamily` 依赖，标准 KPI 通用 |
| macOS 11.5+ (Big Sur) | 支持 | 默认 `MACOSX_DEPLOYMENT_TARGET = 11.5` |
| macOS 10.12 ～ 10.15 | 可选支持 | 在 Xcode 调低 Deployment Target 重编即可 |

---

## 编译与安装

### 1. 使用 Xcode 编译
项目内已集成两个原生 Target，无需手动敲编译命令：
1. 用 Xcode 打开 `HTPGSATADriver.xcodeproj`。
2. 顶部 Scheme 选择 **`HTPGSATADriver`**（建议 Release 配置）并 Build，生成 `HTPGSATADriver.kext`。
3. 顶部 Scheme 切换为 **`htpgsata`** 并 Build，生成用户态命令行工具 `htpgsata`（也可直接运行 `./Tools/build_cli.sh`）。

### 2. 配置 OpenCore 加载
1. 将编译好的 `HTPGSATADriver.kext` 放入 `EFI/OC/Kexts/`。
2. 在 `config.plist -> Kernel -> Add` 中启用 `HTPGSATADriver.kext`（若之前使用过 `CtlnaAHCIPort.kext` 或 `SATA-unsupported.kext`，建议先禁用以免冲突）。
3. 强烈建议首次测试前了解紧急回退参数 `-htpgsataoff`（见下方 Boot-Args 章节）。

---

## 日常操作方法（`htpgsata` 命令速查）

将编译出的 `htpgsata` 放到 `/usr/local/bin/`（或直接在构建目录通过 `./htpgsata` 运行）：

```bash
# 1. 查看所有 SATA 控制器状态、电源模式、ASPM/ALPM、端口协商速率(6Gbps)与硬盘信息
htpgsata status

# 2. 不使用 eSATA 时，一键将控制器 0 切入 PCI D3hot（0W 功耗，有盘在位时会自动拒绝保护数据）
sudo htpgsata off 0

# 3. 需要插盘时，一键将控制器 0 唤醒回 PCI D0
sudo htpgsata on 0

# 4. 强制关闭控制器（忽略在位检查，谨慎使用）
sudo htpgsata off 0 --force

# 5. 动态开关 HIPM/DIPM 链路省电（ALPM）
sudo htpgsata alpm on 0
sudo htpgsata alpm off 0

# 6. 动态开关原生 PCIe ASPM（L0s/L1 + CLKREQ#）
sudo htpgsata aspm on 0
sudo htpgsata aspm off 0

# 7. 手动触发端口重扫（指定端口号或 all）
htpgsata rescan 0 all
htpgsata rescan 0 0

# 8. 刷新缓存、停转并从驱动层安全卸载指定端口（例如控制器 0 的 Port 0）
sudo htpgsata eject 0 0
```

> **提示**：执行 `sudo htpgsata off 0` / `on 0` 的开关状态在**本次开机（含睡眠/唤醒）期间持续保持**；重启电脑后会自动恢复为 `Info.plist` 或 `DeviceProperties` 中配置的默认状态。

---

## 高级配置（端口定制 / 开机默认关闭 / 多控制器）

配置优先级从高到低为：**Boot-Args > OpenCore `DeviceProperties` > `Info.plist` `ControllerConfigs` > `Info.plist` 全局默认值**。

### 1. 类 USB 定制流程（关闭未引出的多余端口）
1. 首次保持默认 `DefaultPortMask = 0xFFFFFFFF` 启动系统。
2. 插入你的 SATA / eSATA 硬盘，执行 `htpgsata status`（或查看 IORegistry 中 `HTPGSATADriver -> HTPGPorts`）。
3. 记下硬盘所在端口对应的 `Mask` 值：
   - `Port 0` -> `0x01`
   - `Port 1` -> `0x02`
   - `Port 2` -> `0x04`
   - `Port 3` -> `0x08`（规律为 `1 << 端口号`，多口按位相加，如 Port 0 + Port 1 = `0x03`）
4. 通过下方任一方式写入端口掩码，重启后未选中的端口将自动关闭 PHY（`DET = 4`）。

### 2. 通过 OpenCore `DeviceProperties` 配置（推荐，升级 Kext 不丢失）
在 `DeviceProperties -> Add -> <你的 SATA 控制器 PCI 路径>`（例如 `PciRoot(0x0)/Pci(0x17,0x0)`）下按需添加：

| Key | Type | 示例值 | 说明 |
| :--- | :--- | :--- | :--- |
| `htpg-port-mask` | Data (4B 小端) | `<01000000>` | 仅启用 Port 0（Port 1 填 `<02000000>`） |
| `htpg-default-off` | Data / Boolean | `<01>` | 开机默认进入 PCI D3hot（0W），按需 `htpgsata on` 唤醒 |
| `htpg-aspm` | Data / Boolean | `<01>` / `<00>` | 开启/关闭原生 PCIe ASPM |
| `htpg-alpm` | Data / Boolean | `<01>` / `<00>` | 开启/关闭 AHCI HIPM/DIPM Slumber |
| `htpg-devslp` | Data / Boolean | `<01>` / `<00>` | 开启/关闭 SATA DevSlp |
| `htpg-disable` | Data / Boolean | `<01>` | 在双 SATA 控制器机器上跳过此控制器（交由系统原厂驱动） |

### 3. 通过 `Info.plist` 的 `ControllerConfigs` 按控制器配置
编辑 `HTPGSATADriver.kext/Contents/Info.plist`，在 `IOKitPersonalities -> HTPGSATADriver -> ControllerConfigs` 下以控制器位置名（如 `SAT0@17`）、PCI BDF（如 `00:17.0`）或 `VID:DID`（如 `8086:06d3`）为键名：

```xml
<key>ControllerConfigs</key>
<dict>
    <key>SAT0@17</key>
    <dict>
        <key>DefaultPowerOff</key>
        <true/>
        <key>PortMask</key>
        <integer>1</integer>
        <key>ASPM</key>
        <true/>
        <key>ALPM</key>
        <true/>
        <key>DevSlp</key>
        <true/>
    </dict>
</dict>
```

---

## 启动参数（Boot-Args）

| Boot-Arg | 说明 |
| :--- | :--- |
| `-htpgsataoff` | **紧急禁用开关**：驱动 `probe()` 直接返回空，自动回退至系统原厂驱动 |
| `-htpgsatadebug` | 开启详细内核调试日志（含中断寄存器 `PxIS` / `PxSERR` / `DET` 状态） |
| `htpgsata_mask=0x01` | 临时覆盖全局端口掩码，用于快速测试 |

查看内核日志命令：
```bash
log show --last 5m --predicate 'eventMessage contains "HTPGSATA"' --info
```

---

## 开源协议与署名声明（GPLv3）

本项目采用 **GNU General Public License v3.0 (`GPL-3.0-only`)** 协议开源，完整条款见根目录 [`LICENSE`](LICENSE) 文件。

使用、引用、修改或基于本项目进行二次开发，**必须严格遵守以下条款**：
1. **强制开源（Copyleft）**：任何引用、整合、修改或基于本项目衍生的代码或二进制分发项目，**必须同样以 GPLv3 协议完整开源**，禁止闭源商用或私自更改为非 GPLv3 兼容协议。
2. **强制署名（依据 GPLv3 第 7(b) 条）**：任何转载、引用、二次分发或衍生作品，**必须完整保留原作者版权声明并在显著位置注明原作者署名**：
   > `Copyright (C) 2026 Angus — Original Project: HTPGSATADriver`
