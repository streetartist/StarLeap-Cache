# 星跃缓存 · StarLeap Cache

星跃为 Windows 11 x64 上的移动硬盘和数据分区提供双层读缓存。选定一个分区后，通过星跃创建的虚拟盘符访问原来的文件。经常读取的数据可以保存在内存和另一块磁盘上，应用启动时还能预热以前读过的内容。

[下载 v0.1.4](https://github.com/streetartist/StarLeap-Cache/releases/tag/v0.1.4) · [使用说明](gui/native/使用说明.txt) · [构建方法](docs/BUILD.md) · [虚拟机验证](docs/VALIDATION.md)

## 选择版本

| 版本 | 一级缓存 | 适用场景 |
| --- | --- | --- |
| [标准版 EXE](https://github.com/streetartist/StarLeap-Cache/releases/download/v0.1.4/StarLeap-Setup-0.1.4-x64.exe) | 默认使用用户态内存缓存，不安装星跃的 L1 驱动 | 首次体验、普通 Windows 环境 |
| [内核测试版 ZIP](https://github.com/streetartist/StarLeap-Cache/releases/download/v0.1.4/StarLeap-Kernel-0.1.4-Win11-x64-VM-TestOnly.zip) | 同一安装程序，另附可选的 `StarLeapL1.sys` 和测试公钥证书 | 仅限有快照的隔离 Windows 11 x64 驱动测试虚拟机 |

两个版本都使用 [WinSpd](https://github.com/winfsp/winspd) 创建虚拟磁盘。安装程序会复用已有的 WinSpd，缺少时从官方发布页下载并校验 MSI。需要离线安装时，可将 [winspd-1.0.20357.msi](https://github.com/winfsp/winspd/releases/download/v1.0B1/winspd-1.0.20357.msi) 放在安装程序旁。

**标准安装程序未签名。** 下载后请用 `Get-FileHash -Algorithm SHA256 .\StarLeap-Setup-0.1.4-x64.exe` 对照 [SHA256SUMS.txt](https://github.com/streetartist/StarLeap-Cache/releases/download/v0.1.4/SHA256SUMS.txt)。内核扩展只有测试签名，未获微软生产签名。请勿在日常电脑上安装测试证书、驱动或更改启动安全设置。[内核测试说明](docs/KERNEL-VM.md)

## 首次使用

1. 先用有备份的非系统数据分区试用。安装后打开星跃，点击「新建」，按磁盘号、盘符、卷标和容量核对分区。启动任务需要管理员权限。
2. 将任务目录放在另一块磁盘上。设置内存预算（L1）、磁盘缓存文件上限（L2）和虚拟盘符。任一级设为 0 可单独关闭，两级都为 0 时直通原盘。
3. 关闭正在占用目标分区的程序。启动后，从**虚拟盘符**访问文件。分区模式独占所选分区，同盘其他分区仍可使用。整盘模式会让整块源盘脱机。
4. 在「应用加速」中添加一个或多个应用，之后照常打开。星跃按应用记录启动期间的读取，至少两次有效启动后，使用重复访问的块预热。
5. 点击窗口关闭按钮默认收起到通知区域。拔盘前，先保存文件、停止任务。整盘模式下需要恢复原盘访问时，点击「释放源盘」。

## 重接与数据保护

- 默认以只读方式连接。开启同步写入后，写请求会修改原盘。缓存文件不能替代备份。
- 断开后内存缓存随会话释放，磁盘缓存可以保留。确认同一块原盘在断开期间未被修改，才选择复用。若曾在另一台电脑使用、发生异常退出或不确定，选择冷重建。
- 勾选保留盘符后，星跃会在运行期间尝试保留原有虚拟盘符。其他设备占用盘符时，系统可能分配备用盘符。
- 目前一次运行一个缓存任务，可为多个应用保留独立的学习记录。实际 USB 桥接芯片、突然断电和具体游戏加载时间仍需分别验证。

## 项目结构

| 路径 | 用途 |
| --- | --- |
| [gui/native](gui/native) | C++ / Qt Widgets 桌面、通知区域、任务配置和应用学习 |
| [engine](engine) | 读缓存、源盘与分区后端、重接检查、OCF 移植和 ETW 采集 |
| [adapters/winspd](adapters/winspd) | WinSpd 虚拟磁盘与内核 L1 的可选绑定 |
| [kernel/l1](kernel/l1) | 仅匹配星跃虚拟磁盘的 KMDF 读缓存扩展 |
| [installer](installer) · [tools](tools) · [tests](tests) | Windows 安装程序、构建脚本与测试 |

## 许可

星跃自有代码采用 [GNU GPL 第 3 版](LICENSE)（`GPL-3.0-only`）。第三方组件保留各自的许可和版权声明。

- [Open CAS Framework](https://github.com/Open-CAS/ocf/tree/aff886fcde4e0ae32c856ba2fb00529157a8ad2d) 及其派生文件保留 [BSD-3-Clause](engine/ocf-port/LICENSE.md)。
- Qt 6.9.2 以动态库形式使用。参见 [Qt 源码](https://download.qt.io/archive/qt/6.9/6.9.2/single/)、[LGPLv3](gui/native/licenses/LGPL-3.0.txt) 和 [第三方说明](gui/native/licenses/THIRD-PARTY.txt)。
- [WinSpd - Windows Storage Proxy Driver, Copyright (C) Bill Zissimopoulos](https://github.com/winfsp/winspd) · [WinSpd v1.0B1 许可](https://github.com/winfsp/winspd/blob/v1.0B1/License.txt)
