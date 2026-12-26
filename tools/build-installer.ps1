#Requires -Version 7.3
param([string]$WixRoot,[string]$InnoRoot,[string]$WinSpdMsi,[string]$Version,[string]$OutputDirectory,[string]$Compiler)
$ErrorActionPreference='Stop'
$root=Split-Path $PSScriptRoot -Parent
$build=Join-Path $root 'build'
if(!$Version){$Version=[regex]::Match((Get-Content "$root\CMakeLists.txt" -Raw),'project\(StarLeapCache VERSION ([0-9.]+)').Groups[1].Value}
if($Version -notmatch '^\d+\.\d+\.\d+$'){throw 'Provide a three-part MSI version.'}
if(!$OutputDirectory){$OutputDirectory=$build}
$out=[IO.Directory]::CreateDirectory($OutputDirectory).FullName
$stage=[IO.Directory]::CreateDirectory("$build\installer-work\$Version").FullName
if(!$WixRoot){$WixRoot="$build\wix314"}
if(!(Test-Path -LiteralPath "$WixRoot\light.exe")){
    $zip="$build\wix314-binaries.zip"
    if(!(Test-Path -LiteralPath $zip)){Invoke-WebRequest 'https://github.com/wixtoolset/wix3/releases/download/wix3141rtm/wix314-binaries.zip' -OutFile $zip}
    if((Get-FileHash $zip).Hash -ne '6AC824E1642D6F7277D0ED7EA09411A508F6116BA6FAE0AA5F2C7DAA2FF43D31'){throw 'Unexpected WiX archive hash.'}
    Expand-Archive $zip $WixRoot -Force
}
$wix=(Get-Item -LiteralPath $WixRoot).FullName
if(!$WinSpdMsi){
    $WinSpdMsi="$build\winspd-1.0.20357.msi"
    if(!(Test-Path -LiteralPath $WinSpdMsi)){Invoke-WebRequest 'https://github.com/winfsp/winspd/releases/download/v1.0B1/winspd-1.0.20357.msi' -OutFile $WinSpdMsi}
}
$driver=(Get-Item -LiteralPath $WinSpdMsi).FullName
if((Get-FileHash -LiteralPath $driver).Hash -ne 'F1157EEF805DCBEC78A477F2B4EE5ABC0049C8A9329444E5D18CAB01D3604265'){throw 'Unexpected WinSpd MSI hash.'}
$signer=Get-AuthenticodeSignature -LiteralPath $driver
if($signer.Status -ne 'Valid' -or $signer.SignerCertificate.Thumbprint -ne '1352B76EF1884FBBC9E41381A9CFAA225DB75FC6'){throw 'WinSpd publisher verification failed.'}
if(!$Compiler){
    foreach($cache in "$build\core-release\CMakeCache.txt","$build\CMakeCache.txt"){
        if(!(Test-Path -LiteralPath $cache)){continue}
        $setting=Select-String -LiteralPath $cache -Pattern '^CMAKE_C_COMPILER:(?:STRING|FILEPATH)=(.+)$' | Select-Object -First 1
        if($setting){$Compiler=$setting.Matches[0].Groups[1].Value;break}
    }
    if(!$Compiler){$Compiler=(Get-Command gcc -ErrorAction Stop).Source}
}
function Checked([string]$program,[string[]]$arguments){
    & $program @arguments
    if($LASTEXITCODE){throw "$program failed with exit code $LASTEXITCODE"}
}
function Digest([string]$value){
    [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData([Text.Encoding]::UTF8.GetBytes($value)))
}
function Esc([string]$value){[Security.SecurityElement]::Escape($value)}
$guard="$stage\idle.dll"
Checked $Compiler @('-std=c11','-Os','-s','-shared','-o',$guard,"$root\installer\idle.c",'-lmsi')
$payloadZip=Get-Item "$build\StarLeap-Native-x64.zip"
$zipDigest=(Get-FileHash $payloadZip.FullName).Hash
$payload="$build\installer-work\payload-$zipDigest"
if(!(Test-Path -LiteralPath "$payload.complete")){
    Expand-Archive -LiteralPath $payloadZip.FullName -DestinationPath $payload -Force
    $null=New-Item -ItemType File -Path "$payload.complete" -Force
}
$dirs=[Collections.Generic.List[string]]::new()
$entries=[Collections.Generic.List[string]]::new()
$ids=[Collections.Generic.List[string]]::new()
$allowedRoot='^(StarLeap(Engine|Applications)?\.exe|Qt6(Core|Gui|Widgets|Concurrent)\.dll|(concrt|msvcp|vccorlib|vcruntime)140[\w]*\.dll|使用说明\.txt)$'
$allowedSub='^(plugins/)?(platforms/qwindows\.dll|styles/qmodernwindowsstyle\.dll|translations/qtbase_zh_CN\.qm|licenses/(GPL-3\.0\.txt|LGPL-3\.0\.txt|OCF-BSD-3-Clause\.txt|THIRD-PARTY\.txt|qtbase-[\d.]+\.spdx\.json))$'
$required=@('StarLeap.exe','StarLeapEngine.exe','StarLeapApplications.exe','Qt6Widgets.dll','platforms/qwindows.dll','translations/qtbase_zh_CN.qm','licenses/THIRD-PARTY.txt','使用说明.txt')
foreach($file in $required){if(!(Test-Path -LiteralPath (Join-Path $payload $file))){throw "Missing release file: $file"}}
function DirectoryId([string]$relative){if(!$relative -or $relative -eq '.'){return 'INSTALLDIR'};'D'+(Digest $relative).Substring(0,24)}
foreach($folder in (Get-ChildItem $payload -Directory -Recurse | Sort-Object FullName)){
    $relative=[IO.Path]::GetRelativePath($payload,$folder.FullName)
    $parentId=DirectoryId ([IO.Path]::GetDirectoryName($relative))
    $id=DirectoryId $relative
    $dirs.Add(('<Fragment><DirectoryRef Id="{0}"><Directory Id="{1}" Name="{2}"/></DirectoryRef></Fragment>' -f $parentId,$id,(Esc $folder.Name)))
}
foreach($file in (Get-ChildItem $payload -File -Recurse | Sort-Object FullName)){
    $relative=[IO.Path]::GetRelativePath($payload,$file.FullName)
    $portable=$relative.Replace('\','/')
    if($portable -notmatch $allowedRoot -and $portable -notmatch $allowedSub){throw "Unexpected release file: $portable"}
    $folderId=DirectoryId ([IO.Path]::GetDirectoryName($relative))
    $token=(Digest $portable).Substring(0,24)
    $shortcut=if($portable -ceq 'StarLeap.exe'){'<Shortcut Id="StartMenu" Directory="ProgramMenuFolder" Name="星跃缓存" Advertise="yes" WorkingDirectory="INSTALLDIR" Icon="StarLeapIcon"/>'}else{''}
    $entries.Add(('<Fragment><DirectoryRef Id="{0}"><Component Id="C{1}" Guid="*" Win64="yes"><File Id="F{1}" Name="{2}" Source="{3}" KeyPath="yes">{4}</File></Component></DirectoryRef></Fragment>' -f $folderId,$token,(Esc $file.Name),(Esc $file.FullName),$shortcut))
    $ids.Add(('<ComponentRef Id="C{0}"/>' -f $token))
}
$manifest=@('<?xml version="1.0" encoding="utf-8"?>','<Wix xmlns="http://schemas.microsoft.com/wix/2006/wi">') + $dirs.ToArray() + $entries.ToArray() + '<Fragment><ComponentGroup Id="ProgramFiles">' + $ids.ToArray() + '</ComponentGroup></Fragment></Wix>'
$manifest | Set-Content -LiteralPath "$stage\Files.wxs" -Encoding utf8
$productId=[guid]::ParseExact((Digest "StarLeap.Cache.x64/$Version").Substring(0,32),'N').ToString('D').ToUpperInvariant()
$icon="$root\gui\native\icons\starleap.ico"
$sourceName="StarLeap-"+[guid]::NewGuid().ToString("N")+".msi"
Checked "$wix\candle.exe" @('-nologo','-arch','x64',"-dProductId=$productId","-dSourceName=$sourceName","-dProductVersion=$Version","-dIcon=$icon","-dGuard=$guard",'-out',"$stage\","$root\installer\Product.wxs","$stage\Files.wxs")
$msi="$stage\StarLeap-x64.msi"
# WiX ICE uses a temporary Windows Installer registration. Link without it on the host;
# the native package is exercised by Windows Installer in the isolated guest.
Checked "$wix\light.exe" @('-nologo','-sval','-spdb','-out',$msi,"$stage\Product.wixobj","$stage\Files.wixobj")
if(!$InnoRoot){$InnoRoot="$build\inno"}
if(!(Test-Path -LiteralPath "$InnoRoot\ISCC.exe")){
    $setup="$build\innosetup-6.4.3.exe"
    if(!(Test-Path -LiteralPath $setup)){Invoke-WebRequest 'https://github.com/jrsoftware/issrc/releases/download/is-6_4_3/innosetup-6.4.3.exe' -OutFile $setup}
    if((Get-FileHash $setup).Hash -ne 'F3C42116542C4CC57263C5BA6C4FEABFC49FE771F2F98A79D2F7628B8762723B' -or
       (Get-AuthenticodeSignature $setup).Status -ne 'Valid'){throw 'Inno Setup compiler verification failed.'}
    $toolProcess=Start-Process -FilePath $setup -WindowStyle Hidden -ArgumentList @('/PORTABLE=1','/CURRENTUSER','/VERYSILENT','/SUPPRESSMSGBOXES','/NORESTART','/NOICONS',('/DIR="'+[IO.Path]::GetFullPath($InnoRoot)+'"')) -Wait -PassThru
    if($toolProcess.ExitCode){throw 'Portable Inno Setup extraction failed.'}
}
$messages="$build\installer-work\ChineseSimplified.isl"
if(!(Test-Path -LiteralPath $messages)){
    if(Test-Path -LiteralPath "$InnoRoot\ChineseSimplified.isl"){Copy-Item -LiteralPath "$InnoRoot\ChineseSimplified.isl" -Destination $messages}
    else{Invoke-WebRequest 'https://raw.githubusercontent.com/jrsoftware/issrc/is-6_4_3/Files/Languages/Unofficial/ChineseSimplified.isl' -OutFile $messages}
}
if((Get-FileHash $messages).Hash -ne 'DCECA9FEA16EA057A64012AC8744A1ECA7DC6CE3187D0C8991ACCBB539F2D4A0'){throw 'Unexpected installer translation.'}
Get-Content "$root\installer\Setup.iss" -Raw -Encoding utf8 | Set-Content "$stage\Setup.iss" -Encoding utf8BOM
$hash=(Get-FileHash -LiteralPath $msi).Hash
Checked "$InnoRoot\ISCC.exe" @('/Q',"/DProductVersion=$Version","/DProductCode={$productId}","/DProductIcon=$icon","/DSetupOutput=$stage","/DChineseMessages=$messages","/DProductMsi=$msi","/DMsiHash=$hash","/DSourceName=$sourceName","$stage\Setup.iss")
$filename="StarLeap-Setup-$Version-x64.exe"
Copy-Item -LiteralPath "$stage\$filename" -Destination (Join-Path $out $filename) -Force
Get-FileHash -LiteralPath (Join-Path $out $filename) | Format-List Path,Hash
