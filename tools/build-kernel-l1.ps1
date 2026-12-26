#Requires -Version 7.3
param([Parameter(Mandatory)][string]$WdkRoot,
    [string]$SdkRoot="${env:ProgramFiles(x86)}\Windows Kits\10",[string]$KitVersion='10.0.26100.0',
    [string]$OutputDirectory)
$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot -Parent
$wdk=(Get-Item -LiteralPath $WdkRoot).FullName
$where="${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs=& $where -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if(!$vs){throw 'MSVC x64 tools are required.'}
$version=(Get-Content -LiteralPath "$vs\VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt").Trim()
$vc="$vs\VC\Tools\MSVC\$version"
$bin="$vc\bin\Hostx64\x64"
if(!$OutputDirectory){$OutputDirectory="$root\build\kernel-l1"}
$stage=[IO.Directory]::CreateDirectory($OutputDirectory).FullName
$package=[IO.Directory]::CreateDirectory("$stage\package").FullName
$km="$wdk\Lib\$KitVersion\km\x64";$wdf="$wdk\Lib\wdf\kmdf\x64\1.33"
function Checked([string]$exe,[string[]]$arguments){
    & $exe @arguments
    if($LASTEXITCODE){throw "$exe failed ($LASTEXITCODE)."}
}
$include=@("$wdk\Include\$KitVersion\km","$wdk\Include\$KitVersion\shared",
    "$SdkRoot\Include\$KitVersion\shared","$wdk\Include\wdf\kmdf\1.33","$vc\include",
    "$SdkRoot\Include\$KitVersion\ucrt")|ForEach-Object {"/I$_"}
$compile=@('/nologo','/c','/TC','/std:c11','/kernel','/O2','/GS','/guard:cf','/Zl','/Zi',
    '/W3','/WX','/D_AMD64_','/DAMD64','/D_WIN64','/DNTDDI_VERSION=0x0a00000c','/D_WIN32_WINNT=0x0a00',
    '/DKMDF_VERSION_MAJOR=1','/DKMDF_VERSION_MINOR=33',"/Fo$stage\l1.obj","/Fd$stage\l1-compile.pdb")
Checked "$bin\cl.exe" ($compile+$include+@("$root\kernel\l1\driver.c"))
Checked "$bin\link.exe" @('/nologo','/driver','/subsystem:native,10.00','/entry:FxDriverEntry','/nodefaultlib',
    '/machine:x64','/release','/dynamicbase','/nxcompat','/guard:cf','/debug:full','/opt:ref,icf',
    "/pdb:$stage\StarLeapL1.pdb",'/pdbaltpath:StarLeapL1.pdb',"/out:$package\StarLeapL1.sys","$stage\l1.obj",
    "$km\bufferoverflowfastfailk.lib","$km\ntoskrnl.lib","$km\hal.lib","$km\wmilib.lib","$km\wdmguid.lib",
    "$wdf\wdfldr.lib","$wdf\wdfdriverentry.lib")
Copy-Item -LiteralPath "$root\kernel\l1\StarLeapL1.inf" -Destination "$package\StarLeapL1.inf" -Force
Checked "$wdk\bin\$KitVersion\x86\Inf2Cat.exe" @("/driver:$package",'/os:10_NI_X64,10_GE_X64')
Get-FileHash -LiteralPath "$package\StarLeapL1.sys","$package\StarLeapL1.cat" | Select-Object Path,Hash
