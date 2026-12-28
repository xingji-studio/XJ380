param(
    [string]$Dist = "dist",
    [string]$Work = "build/xup-pyinstaller",
    [switch]$Console
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
Push-Location $root
try {
    $arguments = @("tools/build_xup_exe.py", "--dist", $Dist, "--work", $Work)
    if ($Console) {
        $arguments += "--console"
    }

    $python = Get-Command py -ErrorAction SilentlyContinue
    if ($null -ne $python) {
        & $python.Source -3 @arguments
    } else {
        $python = Get-Command python -ErrorAction SilentlyContinue
        if ($null -eq $python) {
            throw "Python 3 was not found"
        }
        & $python.Source @arguments
    }
    if ($LASTEXITCODE -ne 0) {
        exit $LASTEXITCODE
    }
} finally {
    Pop-Location
}
