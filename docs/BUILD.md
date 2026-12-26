# 从源码构建

两个下载包来自同一套源码。标准版由桌面程序、缓存引擎、应用采集器和安装程序组成。内核测试版还需要单独构建 `kernel/l1`。以下步骤只构建文件，不安装星跃或加载驱动。

## 环境

- Windows 11 x64、PowerShell 7.3 或更高版本、Git、Python 3 和 CMake 3.24 或更高版本。
- x64 MinGW GCC，带 winpthreads 和 `mingw32-make`。验证使用 w64devkit GCC 15.2。
- Visual Studio 的 MSVC x64 桌面 C++ 工具及 Windows SDK。桌面程序使用 Qt 6.9.2 MSVC x64，包含 Widgets、Concurrent、Windows 平台插件、Modern Windows 样式插件和中文翻译。
- [WinSpd v1.0B1](https://github.com/winfsp/winspd/tree/v1.0B1) 的 `inc` 头文件目录。构建不要求系统已安装其驱动。
- 可选驱动构建需要 WDK 10.0.26100.0 和 KMDF 1.33。

下面使用示例依赖路径。按本机目录修改，在仓库根目录运行。

## 核心与测试

```powershell
$env:PYTHONUTF8 = '1'
./tools/build.ps1
```

脚本拉取 [OCF v26.09](https://github.com/Open-CAS/ocf/tree/aff886fcde4e0ae32c856ba2fb00529157a8ad2d)，校验固定提交，再运行 `tools/bootstrap.py`、CMake 和 CTest。OCF 源码放在 `vendor/ocf`。离线时可预先将该提交的 Git 工作树放到这个位置。

**修改移植层前请注意**，`bootstrap.py` 会根据上游重新生成 `engine/ocf-port`、`engine/ocf-overrides` 和 `tests/ocf-smoke` 下的相关源文件。开发时请同时维护生成脚本。已有构建目录时，可直接使用 `cmake --build build` 和 `ctest --test-dir build --output-on-failure`。

## 桌面程序与标准安装包

```powershell
git clone --depth 1 --branch v1.0B1 https://github.com/winfsp/winspd.git vendor/winspd
./tools/build-native-gui.ps1 -QtRoot 'C:\Qt\6.9.2\msvc2022_64' -WinSpdInclude "$PWD\vendor\winspd\inc"
./tools/build-installer.ps1
```

如果 Qt 翻译包单独安装，请用 `-Translation` 传入 `qtbase_zh_CN.qm` 的完整路径。`-CoreCompiler` 和 `-MakeProgram` 可分别指定 GCC、MinGW Make 的完整路径。

安装程序使用 WiX 3.14.1、Inno Setup 6.4.3 和简体中文语言文件。脚本在缺少构建依赖时下载并核对固定散列值。已备好这些依赖时，可通过 `-WixRoot`、`-InnoRoot` 和 `-WinSpdMsi` 指定路径。WinSpd MSI 只用于构建时校验，安装程序复用已安装的 WinSpd 或另行获取原版 MSI。

| 产物 | 内容 |
| --- | --- |
| `build/StarLeap-Native-x64.zip` | 便携桌面程序和依赖，运行时需要 WinSpd |
| `build/StarLeap-Setup-0.1.4-x64.exe` | 标准安装程序，无星跃 L1 扩展 |

## 可选内核扩展

```powershell
./tools/build-kernel-l1.ps1 -WdkRoot 'C:\Program Files (x86)\Windows Kits\10'
```

`-WdkRoot` 下应有 `Include`、`Lib` 和 `bin`。如果 Windows SDK 与 WDK 分开安装，可再传入 `-SdkRoot`。脚本使用 MSVC 编译驱动，并调用 Inf2Cat 生成目录文件。输出位于 `build/kernel-l1/package`，也可以传入 `-OutputDirectory` 使用独立目录。

本地构建产物未签名。GitHub 的内核测试包另外包含自签名驱动、目录文件和公钥证书。签名私钥不随源码分发。仅在专用虚拟机中进行驱动测试，见[测试指南](KERNEL-VM.md)。

[WinSpd - Windows Storage Proxy Driver, Copyright (C) Bill Zissimopoulos](https://github.com/winfsp/winspd)
