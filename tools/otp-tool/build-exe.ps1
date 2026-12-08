# Build the standalone Windows executable for the Chain Captain tool.
#
#   .\build-exe.ps1              # build, keep the ~43 MB onefile exe
#   .\build-exe.ps1 -Open        # build, then launch it
#
# Requires: python on PATH with PySide6 and pyserial installed.
param(
    [switch]$Open
)

$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    if (-not (Test-Path 'app.ico')) {
        Write-Host 'app.ico missing, generating from the device icon ...'
        python -c @"
from PIL import Image
src = Image.open(r'..\..\chain-captain\userdemo\main\assets\images\apps\pwd.png').convert('RGBA')
src.save('app.ico', sizes=[(16,16),(32,32),(48,48),(64,64),(128,128),(256,256)])
"@
    }

    python -m PyInstaller --noconfirm --clean --onefile --windowed `
        --name ChainCaptainTool `
        --icon app.ico `
        --hidden-import serial.tools.list_ports `
        --exclude-module bleak `
        --exclude-module tkinter `
        --exclude-module PySide6.QtNetwork `
        --exclude-module PySide6.QtQml `
        --exclude-module PySide6.QtQuick `
        --exclude-module PySide6.QtWebEngineCore `
        otp_tool.py

    $exe = Join-Path $PSScriptRoot 'dist\ChainCaptainTool.exe'
    if (-not (Test-Path $exe)) {
        throw "build finished but $exe is missing"
    }
    $sizeMb = [math]::Round((Get-Item $exe).Length / 1MB, 1)
    Write-Host "`nBuilt: $exe  ($sizeMb MB)"

    if ($Open) {
        Start-Process -FilePath $exe -ArgumentList '--port', 'COM4'
    }
}
finally {
    Pop-Location
}
