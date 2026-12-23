[CmdletBinding()]
param(
    [ValidateSet('x64','ARM64')][string]$Architecture = $(if([System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture -eq 'Arm64'){'ARM64'}else{'x64'}),
    [string]$FixtureA = '',
    [string]$FixtureB = '',
    [switch]$Interactive,
    [ValidateRange(1,10)][int]$NativeTestRepeats = 1,
    [string]$Output = ''
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot/../..").Path
$build = Join-Path ([System.IO.Path]::GetTempPath()) ("dqd-b2-" + [guid]::NewGuid().ToString('N'))
function Run([string]$program,[string[]]$arguments) {
    & $program @arguments
    if ($LASTEXITCODE -ne 0) { throw "$program failed with exit $LASTEXITCODE" }
}
try {
    if ([bool]$FixtureA -ne [bool]$FixtureB -or ($Interactive -and !$FixtureA)) { throw 'Specify both fixture names for virtual I/O; interactive requires fixtures.' }
    if ($FixtureA -and $FixtureA -eq $FixtureB) { throw 'Choose distinct, uniquely named virtual ports.' }
    if ([System.Runtime.InteropServices.RuntimeInformation]::OSArchitecture.ToString() -ine $Architecture) { throw 'Use the actual native architecture.' }
    Run git @('-C',$root,'rev-parse','HEAD')
    Get-CimInstance Win32_OperatingSystem | Select-Object Caption,Version,BuildNumber,OSArchitecture | Format-List
    Run dotnet @('--info')
    Run cmake @('-S',"$root/native/windows",'-B',"$build/native",'-A',$Architecture)
    Run cmake @('--build',"$build/native",'--config','Release','--parallel')
    $testStart = Get-Date
    try {
        # Repeat to expose intermittent native faults, never retry a failure
        # until it passes. Capture any available Application Error record.
        Run ctest @('--test-dir',"$build/native",'-C','Release','--output-on-failure','--verbose','--repeat',"until-fail:$NativeTestRepeats")
    } catch {
        Write-Host 'Native CTest failed; querying recent Windows Application Error reports.'
        try {
            $events = @(Get-WinEvent -FilterHashtable @{LogName='Application'; StartTime=$testStart; Id=1000,1001} -ErrorAction SilentlyContinue |
                Where-Object {$_.Message -match 'windows_native_fault_tests\.exe|windows_policy_tests\.exe'})
            if ($events.Count) {$events | Format-List TimeCreated,ProviderName,Id,Message | Out-String | Write-Host}
            else {Write-Host 'No matching Windows Application Error/WER event available.'}
        } catch {Write-Host "Application Error lookup unavailable: $_"}
        throw
    }
    $native = "$build/native/Release"
    $dll = "$native/DQD.MIDI.Native.dll"
    # PE header machine test, independent of compiler or host report.
    $bytes = [IO.File]::ReadAllBytes($dll)
    $pe = [BitConverter]::ToInt32($bytes,0x3c)
    $machine = [BitConverter]::ToUInt16($bytes,$pe+4)
    $expected = if($Architecture -eq 'ARM64'){0xAA64}else{0x8664}
    if($machine -ne $expected){throw ('Unexpected dll machine 0x{0:X}' -f $machine)}
    Write-Host ('Native PE machine=0x{0:X}' -f $machine)
    $vswhere = "${env:ProgramFiles(x86)}/Microsoft Visual Studio/Installer/vswhere.exe"
    if (!(Test-Path $vswhere)) {throw 'vswhere not found; install the native C++ build tools.'}
    $vs = & $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath | Select-Object -First 1
    if (!$vs) {$vs = & $vswhere -latest -products '*' -property installationPath | Select-Object -First 1}
    $dump = Get-ChildItem "$vs/VC/Tools/MSVC" -Recurse -Filter dumpbin.exe | Where-Object {$_.FullName -match 'Host(x64|arm64)[\\/](x64|arm64)[\\/]dumpbin.exe$'} | Select-Object -First 1
    if (!$dump) {throw 'dumpbin not found'}
    Run $dump.FullName @('/DEPENDENTS',$dll)
    $exports = & $dump.FullName /EXPORTS $dll
    if ($LASTEXITCODE -ne 0){throw 'dumpbin /EXPORTS failed'}
    $exports | Write-Host
    $names = @($exports | ForEach-Object {if($_ -match '^\s*\d+\s+[0-9A-Fa-f]+\s+[0-9A-Fa-f]+\s+(\S+)'){$Matches[1]}})
    if ($names.Count -ne 1 -or $names[0] -cne 'dqd_midi_get_api'){throw "Unexpected native exports: $names"}
    Run dotnet @('build',"$root/tests/windows/WindowsConsumer.csproj",'-c','Release','-o',"$build/consumer")
    Copy-Item $dll "$build/consumer/"
    if ($Output) {
        New-Item -ItemType Directory -Path $Output -Force | Out-Null
        Copy-Item "$build/consumer/*" $Output -Recurse -Force
        Copy-Item "$native/windows_native_fault_tests.exe" $Output -Force
        Copy-Item "$native/windows_policy_tests.exe" $Output -Force
        & git -C $root rev-parse HEAD | Set-Content (Join-Path $Output 'revision.txt')
    }
    # No special native resolver, Windows TFM, managed projection, or PATH setting.
    $arguments = @("$build/consumer/WindowsConsumer.dll")
    if ($FixtureA) {$arguments += @($FixtureA,$FixtureB)}
    if ($Interactive) {$arguments += '--interactive'}
    Run dotnet @("$build/consumer/WindowsConsumer.dll",'--prepare-first')
    Run dotnet $arguments
    if ($FixtureA) {Run "$native/windows_native_fault_tests.exe" @($FixtureA,"$build/consumer/b2-fixture-a.ids")}
    else {Write-Host 'Native WinRT virtual traffic unavailable/not requested; not qualified.'}
} finally {
    if (Test-Path $build) {Remove-Item $build -Recurse -Force}
}
