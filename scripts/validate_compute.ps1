param(
    [string]$Exe = "$PSScriptRoot\..\build-windows\cdsp_peak.exe",
    [int]$MinMs = 100,
    [int]$Samples = 5,
    [string]$OutputDirectory = "$PSScriptRoot\..\results\compute-current"
)
$ErrorActionPreference = 'Stop'
New-Item -ItemType Directory -Force -Path $OutputDirectory | Out-Null
$scenarios = 'fp32-vmuladd,fp16-vmpyacc,qf16-vmpyadd,qf32-vmpyadd,int8-vrmpyacc,int8-vrmpy-add,hmx-resource,hmx-cached,hmx-lock,hmx-int8-ub,hmx-int8-cm-ub,hmx-int8-uh,hmx-int8-ub-x16,hmx-int8-uh-x16,hmx-int8-ub-full-x16,hmx-int8-ub-full-x32,hmx-int8-ub-full-x64,hmx-int8-uh2x2-full-x64,hmx-int8-ub-adeep32,hmx-int8-ub-wdeep-full-x64,hmx-int8-ub-wdeep-full-x256,hmx-fp16-hf-x64,hmx-int4-ub-wn2x-full-x64'
$binaryDirectory = Split-Path (Resolve-Path $Exe)
$metadata = [ordered]@{
    timestamp = (Get-Date).ToString('o')
    processor = @((Get-CimInstance Win32_Processor).Name)
    os = (Get-CimInstance Win32_OperatingSystem).Caption
    command = "$Exe --scenario $scenarios --min-ms $MinMs --samples $Samples"
    revision = (git -C "$PSScriptRoot\.." rev-parse HEAD)
    working_tree = @(git -C "$PSScriptRoot\.." status --short)
    sha256 = @(Get-ChildItem $binaryDirectory -File | Where-Object {
        $_.Name -eq 'cdsp_peak.exe' -or $_.Name -like 'libcdsp_peak_skel_v4_*.so'
    } | Get-FileHash -Algorithm SHA256 | Select-Object Path, Hash)
}
$metadata | ConvertTo-Json -Depth 5 | Set-Content -Encoding utf8 "$OutputDirectory\metadata.json"
& $Exe --scenario $scenarios --min-ms $MinMs --samples $Samples 2>&1 |
    Tee-Object -FilePath "$OutputDirectory\compute-hmx.txt"
if ($LASTEXITCODE -ne 0) { throw "Compute/HMX validation failed: $LASTEXITCODE" }
