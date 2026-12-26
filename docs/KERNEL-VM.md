# 星跃缓存 0.1.4 内核版 · 虚拟机测试指南

**仅供开发者在隔离的 Windows 11 x64 虚拟机内测试。** 驱动只带自签测试签名，未获微软生产签名。请勿在宿主机、日常电脑或包含重要数据的系统中安装驱动或导入测试证书。若没有专用驱动测试环境，请使用[标准版](https://github.com/streetartist/StarLeap-Cache/releases/download/v0.1.4/StarLeap-Setup-0.1.4-x64.exe)。

## 压缩包内容

| 文件 | 用途 |
| --- | --- |
| `StarLeap-Setup-0.1.4-x64.exe` | 与标准版完全相同的桌面程序和引擎安装包。只运行它不会安装星跃 L1 扩展 |
| `Driver/StarLeapL1.inf`、`.sys`、`.cat` | 匹配 `SCSI\DiskWinSpd__StarLeap_Cache__` 的 KMDF 读缓存扩展。驱动 INF 版本为 0.1.0.0 |
| `TestCertificate/StarLeapL1-VM-TestOnly.cer` | 本次签名的公钥证书，不含私钥 |
| `LICENSE` | 星跃自有代码的 GPLv3 许可 |

[发布页](https://github.com/streetartist/StarLeap-Cache/releases/tag/v0.1.4)提供压缩包 SHA-256。测试证书的 **文件 SHA-256** 为 `AE1272187E2793124867A90A9D31635A5287DF6FB079B92C0970138CD15C3928`。证书到期时间为 2027-03-26 10:33:28 UTC，签名未加时间戳。此证书仅供代码签名测试，请勿导入 BIOS 或 UEFI。

## 在已有的测试环境中验证

1. 为隔离的虚拟机建立快照，准备一块可丢弃的虚拟硬盘和测试分区。不要将真实磁盘直通给虚拟机。解压后核对发布页的校验值。
2. 在来宾内安装标准程序和 WinSpd，停止任务并完全退出星跃。请按微软的[驱动测试签名说明](https://learn.microsoft.com/windows-hardware/drivers/install/test-signing)和[测试证书说明](https://learn.microsoft.com/windows-hardware/drivers/install/installing-a-test-certificate-on-a-test-computer)确认专用来宾已按实验室要求配置。普通系统报告证书不受信任是预期结果。
3. 在来宾内以管理员身份打开终端，进入解压目录，使用 [PnPUtil](https://learn.microsoft.com/windows-hardware/drivers/devtest/pnputil-command-syntax) 预装扩展。安装命令为 `pnputil /add-driver .\Driver\StarLeapL1.inf /install`。记录返回的 OEM INF 名称。在测试启动环境下重新启动来宾后再创建任务，不要在任务运行时切换驱动版本。
4. 选择测试虚拟硬盘上的**单个数据分区**，为 L1 分配非零容量。内核路径要求卷和父磁盘的移除通知均可用。整盘模式不使用这条路径。
5. 做性能对照时，核对引擎输出中 `DEVICE` 记录的 `l1_backend` 字段。`kernel` 表示已绑定，`user` 表示用户态，`off` 表示 L1 已关闭。仅有设备或服务条目不足以确认绑定。绑定失败时，引擎会尝试分配用户态 L1。对照实验可以在启动引擎前仅为该测试进程设置 `STARLEAP_L1_BACKEND=user`。
6. 测试结束后先停止缓存任务，退出星跃，再恢复测试前的虚拟机快照。不要卸载其他软件共享的 WinSpd。

这个扩展只处理一级读缓存。用户态仍管理源分区、二级缓存、写入、应用学习和预热。写入会使重叠缓存失效。未保存的数据和系统缓冲区中的写入仍可能在异常中断时丢失。

[对应源码](https://github.com/streetartist/StarLeap-Cache/tree/v0.1.4) · [验证记录](https://github.com/streetartist/StarLeap-Cache/blob/v0.1.4/docs/VALIDATION.md)

[WinSpd - Windows Storage Proxy Driver, Copyright (C) Bill Zissimopoulos](https://github.com/winfsp/winspd)
