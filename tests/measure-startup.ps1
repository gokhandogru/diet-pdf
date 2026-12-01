[CmdletBinding()]
param(
    [string]$Executable = '',
    [ValidateRange(1,100)][int]$Runs = 20,
    [ValidateRange(0,10000)][int]$SettleMilliseconds = 1000,
    [string]$ResultDirectory = ''
)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$root = Split-Path -Parent $PSScriptRoot
if(-not $Executable) { $Executable = Join-Path $root 'build\installed-validation\DietPdf.exe' }
if(-not $ResultDirectory) { $ResultDirectory = Join-Path $PSScriptRoot 'startup-results' }
if(-not (Test-Path -LiteralPath $Executable)) { throw 'The tested application executable does not exist.' }
if(Get-Process -Name TinyPdf,DietPdf -ErrorAction SilentlyContinue) { throw 'Close all Diet PDF and older Tiny PDF Reader windows before measuring launch times.' }
New-Item -ItemType Directory -Force -Path $ResultDirectory | Out-Null

if(-not ('TinyPdfTest.Display' -as [type])) {
    Add-Type -TypeDefinition @'
using System.Runtime.InteropServices;
namespace TinyPdfTest {
    public static class Display {
        [DllImport("user32.dll")] private static extern System.IntPtr SetThreadDpiAwarenessContext(System.IntPtr context);
        [DllImport("user32.dll")] public static extern uint GetDpiForSystem();
        [DllImport("user32.dll")] public static extern int GetSystemMetrics(int index);
        public static int[] Capture() {
            var old = SetThreadDpiAwarenessContext(new System.IntPtr(-4));
            if (old == System.IntPtr.Zero) throw new System.InvalidOperationException("Could not set the metadata query DPI context.");
            try { return new int[] { (int)GetDpiForSystem(), GetSystemMetrics(0), GetSystemMetrics(1) }; }
            finally { SetThreadDpiAwarenessContext(old); }
        }
    }
}
'@
}
$os=Get-CimInstance Win32_OperatingSystem
$cpu=Get-CimInstance Win32_Processor | Select-Object -First 1
$machine=Get-CimInstance Win32_ComputerSystem
$display=[TinyPdfTest.Display]::Capture()
$environment=[ordered]@{
    measurement='complete process launch to first page paint/composition with text ready'
    mode='warm repeated launches; not first-after-restart'
    executable=$Executable
    executableSha256=(Get-FileHash -LiteralPath $Executable -Algorithm SHA256).Hash.ToLowerInvariant()
    windows=$os.Caption
    windowsVersion=$os.Version
    windowsBuild=$os.BuildNumber
    cpu=$cpu.Name
    cores=$cpu.NumberOfCores
    logicalProcessors=$cpu.NumberOfLogicalProcessors
    memoryGiB=[math]::Round($machine.TotalPhysicalMemory/1GB,2)
    displayQueryContext='PerMonitorV2'
    systemDpi=$display[0]
    systemScalePercent=$display[0]*100.0/96.0
    primaryScreenWidth=$display[1]
    primaryScreenHeight=$display[2]
    powerScheme=((& powercfg /GETACTIVESCHEME) -join ' ').Trim()
    disks=@(Get-CimInstance Win32_DiskDrive | Select-Object Model,MediaType,InterfaceType,Size)
    physicalDisks=@(Get-PhysicalDisk | Select-Object FriendlyName,MediaType,Size)
    executableDriveDisk=@(Get-Partition -DriveLetter ([System.IO.Path]::GetPathRoot($Executable).Substring(0,1)) | Get-Disk | Select-Object Number,FriendlyName,BusType,Size)
    stopwatchFrequency=[Diagnostics.Stopwatch]::Frequency
    runsPerDocument=$Runs
    settleMillisecondsBetweenClosedProcesses=$SettleMilliseconds
    fixtures=@()
}
$rows=[System.Collections.Generic.List[object]]::new()
foreach($name in @('simple.pdf','unicode.pdf','multipage.pdf')) {
    $pdf=Join-Path $PSScriptRoot ('fixtures\'+$name)
    $environment.fixtures += @{name=$name;sha256=(Get-FileHash -LiteralPath $pdf -Algorithm SHA256).Hash.ToLowerInvariant()}
    for($run=1;$run -le $Runs;$run++) {
        $json=Join-Path $ResultDirectory ($name+'.'+$run+'.json')
        if(Test-Path -LiteralPath $json) { Remove-Item -LiteralPath $json }
        $startInfo=[Diagnostics.ProcessStartInfo]::new()
        $startInfo.FileName=$Executable
        $startInfo.WorkingDirectory=Split-Path -Parent $Executable
        $startInfo.UseShellExecute=$false
        $startInfo.CreateNoWindow=$false
        $startInfo.ArgumentList.Add('--benchmark')
        $startInfo.ArgumentList.Add($pdf)
        $startInfo.ArgumentList.Add($json)
        $startQpc=[Diagnostics.Stopwatch]::GetTimestamp()
        $process=[Diagnostics.Process]::Start($startInfo)
        if(-not $process.WaitForExit(15000)) {
            # Only the test process started immediately above is terminated.
            $process.Kill($true)
            throw "Benchmark process did not close normally for $name run $run."
        }
        if($process.ExitCode -ne 0 -or -not (Test-Path -LiteralPath $json)) { throw "No successful page-presentation result for $name run $run." }
        $result=Get-Content -Raw -LiteralPath $json | ConvertFrom-Json
        if($result.qpc_frequency -ne [Diagnostics.Stopwatch]::Frequency) { throw 'Launcher and application performance-clock frequencies differ.' }
        $elapsed=([double]$result.present_qpc-[double]$startQpc)*1000.0/[double]$result.qpc_frequency
        if($elapsed -lt 0 -or $elapsed -gt 15000) { throw 'Invalid cross-process timing result.' }
        $record=[pscustomobject]@{
            document=$name;run=$run;launch_to_present_ms=[math]::Round($elapsed,3)
            main_to_present_ms=$result.main_to_page_ms;passes_300ms=($elapsed -le 300)
            start_qpc=$startQpc;present_qpc=$result.present_qpc;qpc_frequency=$result.qpc_frequency
            endpoint=$result.endpoint
        }
        $rows.Add($record)
        Write-Output ("{0} {1}/{2}: {3:N1} ms" -f $name,$run,$Runs,$elapsed)
        $process.Dispose()
        Start-Sleep -Milliseconds $SettleMilliseconds
    }
}
$rows | Export-Csv -NoTypeInformation -Encoding utf8 -LiteralPath (Join-Path $ResultDirectory 'startup-raw.csv')
$summary=@($rows | Group-Object document | ForEach-Object {
    $sorted=@($_.Group.launch_to_present_ms | Sort-Object)
    $count=$sorted.Count
    $median=if($count%2){$sorted[[int][math]::Floor($count/2)]}else{($sorted[$count/2-1]+$sorted[$count/2])/2}
    [ordered]@{document=$_.Name;runs=$count;median_ms=[math]::Round($median,3);min_ms=$sorted[0];max_ms=$sorted[-1];missed_300ms=@($_.Group | Where-Object { -not $_.passes_300ms }).Count}
})
$report=[ordered]@{environment=$environment;summary=$summary;allRunsMeet300ms=(@($rows | Where-Object { -not $_.passes_300ms }).Count -eq 0)}
$report | ConvertTo-Json -Depth 8 | Set-Content -LiteralPath (Join-Path $ResultDirectory 'startup-summary.json') -Encoding utf8
$summary | ConvertTo-Json -Depth 4
if(-not $report.allRunsMeet300ms) { Write-Warning 'One or more measured launches missed the agreed 300 ms target; all runs are retained in the report.' }
