$ErrorActionPreference = "Stop"
Set-Location -Path $PSScriptRoot
Remove-Item Env:VKRT_DIR, Env:VKRT_RAYGEN, Env:VKRT_MISS, Env:VKRT_HIT, Env:ISEC_SPV, Env:NO_TRACE -ErrorAction SilentlyContinue
$outDir = Join-Path $PSScriptRoot "results"
New-Item -ItemType Directory -Force -Path $outDir | Out-Null

function Run-Capture([string]$name, [scriptblock]$action) {
    Write-Host "== $name =="
    & $action *> (Join-Path $outDir $name)
    Get-Content (Join-Path $outDir $name) | Select-String -Pattern 'GPU:|BUDGET|STACK|vkQueueSubmit|vkQueueWaitIdle' | ForEach-Object { $_.Line }
}

Run-Capture "vkrt_raygen_8k_local.txt" { & .\vkrt_test.exe 64 64 many }

$env:VKRT_RAYGEN = "syn_ssbo.spv"
Run-Capture "vkrt_syn_ssbo.txt" { & .\vkrt_test.exe 64 64 many }
$env:VKRT_RAYGEN = "syn_local.spv"
Run-Capture "vkrt_syn_local_8k.txt" { & .\vkrt_test.exe 64 64 many }
$env:VKRT_RAYGEN = "syn_local32k.spv"
Run-Capture "vkrt_syn_local_32k.txt" { & .\vkrt_test.exe 64 64 many }
Remove-Item Env:VKRT_RAYGEN -ErrorAction SilentlyContinue

$env:ISEC_SPV = "isec_tiny.spv"
Run-Capture "isec_tiny.txt" { & .\isec_test.exe 16 16 }
$env:ISEC_SPV = "isec_merged.spv"
Run-Capture "isec_merged.txt" { & .\isec_test.exe 16 16 }
Remove-Item Env:ISEC_SPV -ErrorAction SilentlyContinue

Write-Host ""
Write-Host "Done. Logs written to $outDir"
Write-Host "See REPORT.md for the full analysis and expected results."
