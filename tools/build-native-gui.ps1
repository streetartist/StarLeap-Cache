#Requires -Version 7.3
param(
    [string]$QtRoot,
    [string]$CrtDir,
    [string]$Translation,
    [string]$WinSpdInclude,
    [string]$CoreCompiler,
    [string]$MakeProgram
)
$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot -Parent
if (!$QtRoot) { $QtRoot=Join-Path $root 'build\qt-sdk' }
$QtRoot=(Get-Item -LiteralPath $QtRoot).FullName
$build=Join-Path $root 'build\native-release'
$dest=Join-Path $root 'build\StarLeap-x64'
function Checked([string]$Command,[string[]]$Arguments) {
    & $Command @Arguments
    if ($LASTEXITCODE) { throw "$Command failed with $LASTEXITCODE." }
}
$core="$root\build\core-release"
$cache="$root\build\CMakeCache.txt"
function Cached([string]$name) {
    if(Test-Path -LiteralPath $cache){
        $match=Select-String -LiteralPath $cache -Pattern ('^'+$name+':(?:STRING|PATH|FILEPATH)=(.+)$') | Select-Object -First 1
        if($match){return $match.Matches[0].Groups[1].Value}
    }
}
if(!$WinSpdInclude){$WinSpdInclude=Cached 'STARLEAP_WINSPD_INCLUDE'}
if(!$CoreCompiler){$CoreCompiler=Cached 'CMAKE_C_COMPILER'}
if(!$MakeProgram){$MakeProgram=Cached 'CMAKE_MAKE_PROGRAM'}
if(!$CoreCompiler){$CoreCompiler=(Get-Command gcc -ErrorAction Stop).Source}
if(!$MakeProgram){$MakeProgram=(Get-Command mingw32-make -ErrorAction Stop).Source}
if(!$WinSpdInclude -or !(Test-Path -LiteralPath "$WinSpdInclude\winspd\winspd.h")){throw 'Provide -WinSpdInclude pointing at the WinSpd v1.0B1 inc folder.'}
Checked cmake @('-S',$root,'-B',$core,'-G','MinGW Makefiles',"-DCMAKE_C_COMPILER=$CoreCompiler","-DCMAKE_MAKE_PROGRAM=$MakeProgram","-DSTARLEAP_WINSPD_INCLUDE=$WinSpdInclude",'-DCMAKE_BUILD_TYPE=Release')
Checked cmake @('--build',$core,'--target','StarLeapEngine','StarLeapApplications','--parallel','4')
Checked cmake @('-S',"$root\gui\native",'-B',$build,'-A','x64',"-DCMAKE_PREFIX_PATH=$QtRoot")
Checked cmake @('--build',$build,'--config','Release','--parallel','6')
if (!$CrtDir) {
    $vswhere=Join-Path ([Environment]::GetFolderPath('ProgramFilesX86')) 'Microsoft Visual Studio\Installer\vswhere.exe'
    $vs=& $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    $kits=Get-ChildItem -Directory -LiteralPath "$vs\VC\Redist\MSVC" |
        Where-Object Name -match '^\d+\.\d+\.\d+$' | Sort-Object { [version]$_.Name } -Descending
    $CrtDir=(Get-ChildItem -Directory -LiteralPath "$($kits[0].FullName)\x64" -Filter 'Microsoft.VC*.CRT' | Select-Object -First 1).FullName
}
if (!(Test-Path -LiteralPath "$CrtDir\vcruntime140.dll")) { throw 'Provide -CrtDir with the x64 Microsoft VC runtime.' }
if (!$Translation) { $Translation="$QtRoot\translations\qtbase_zh_CN.qm" }
$folders=@($dest,"$dest\platforms","$dest\styles","$dest\licenses","$dest\translations")
foreach ($path in $folders) { $null=[IO.Directory]::CreateDirectory($path) }
Copy-Item -LiteralPath "$build\Release\StarLeap.exe" -Destination $dest
foreach ($helper in 'StarLeapEngine.exe','StarLeapApplications.exe') {
    Copy-Item -LiteralPath "$core\$helper" -Destination $dest
}
foreach ($lib in 'Qt6Core','Qt6Gui','Qt6Widgets','Qt6Concurrent') {
    Copy-Item -LiteralPath "$QtRoot\bin\$lib.dll" -Destination $dest
}
Copy-Item -LiteralPath "$QtRoot\plugins\platforms\qwindows.dll" -Destination "$dest\platforms"
Copy-Item -LiteralPath "$QtRoot\plugins\styles\qmodernwindowsstyle.dll" -Destination "$dest\styles"
Get-ChildItem -LiteralPath $CrtDir -File -Filter '*.dll' | Copy-Item -Destination $dest
if (Test-Path -LiteralPath $Translation) { Copy-Item -LiteralPath $Translation -Destination "$dest\translations" }
Copy-Item -LiteralPath "$root\vendor\ocf\LICENSE.md" -Destination "$dest\licenses\OCF-BSD-3-Clause.txt"
Get-ChildItem -LiteralPath "$root\gui\native\licenses" -File | Copy-Item -Destination "$dest\licenses"
if (Test-Path "$QtRoot\sbom") { Get-ChildItem -LiteralPath "$QtRoot\sbom" -Filter 'qtbase-*.spdx.json' | Copy-Item -Destination "$dest\licenses" }
Copy-Item -LiteralPath "$root\gui\native\使用说明.txt" -Destination "$dest\使用说明.txt"
$package=Join-Path $root 'build\StarLeap-Native-x64.zip'
Compress-Archive -Path "$dest\*" -DestinationPath $package -CompressionLevel Optimal -Force
Write-Output $package
