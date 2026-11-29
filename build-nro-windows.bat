<# : batch part, PowerShell reads all of this as a comment
@echo off
setlocal
rem The Switch NRO from your own copy of the game, built inside the scbl-nx builder container. Needs only Docker
rem Desktop. Double-click this file and choose your Wii U disc image (.wux or .wud, with its .key beside it), or
rem Blacklist.rpx in the extracted game's code folder; or drop the image or the extracted game's folder onto it.
rem The SD card folder is made in out\ beside this file. Everything else is in the PowerShell part below.
set "SCBL_SELF=%~f0"
set "SCBL_ARG=%~1"
powershell -NoProfile -ExecutionPolicy Bypass -Command "Invoke-Expression ([IO.File]::ReadAllText($env:SCBL_SELF))"
exit /b %errorlevel%
#>

# Your game is mounted read only into the container and never leaves this computer. The recompiled code and the build
# are kept in the Docker volume scbl-nx-cache, so later runs are quicker ("docker volume rm scbl-nx-cache" removes it).
#   SCBL_IMAGE          the builder image (default ghcr.io/itouchdennis/scbl-nx-builder:latest)
#   OUT                 the output folder (default out\ beside this file)
#   SCBL_JOBS           parallel compiles (default: about one per 2 GB of free memory)
#   SCBL_ANY_RELEASE=1  build from a release other than the tested one
#   WIIU_COMMON_KEY     your console's Wii U common key (32 hex digits), if no common.key lies beside the image
#   SCBL_NO_PAUSE=1     close at once at the end instead of waiting for Enter (CI)

# native tools report through exit codes here: with Stop, Windows PowerShell would turn their stderr into errors
$ErrorActionPreference = 'Continue'
$Image = if ($env:SCBL_IMAGE) { $env:SCBL_IMAGE } else { 'ghcr.io/itouchdennis/scbl-nx-builder:latest' }
$Here = Split-Path -Parent $env:SCBL_SELF
$Out = if ($env:OUT) { $env:OUT } else { Join-Path $Here 'out' }

function Finish($code) {
    if (-not $env:SCBL_NO_PAUSE) {
        Write-Host ''
        Read-Host 'Press Enter to close this window' | Out-Null
    }
    exit $code
}
function Fail($msg) {
    Write-Host ''
    Write-Host "error: $msg" -ForegroundColor Red
    Finish 1
}
function Step($msg) {
    Write-Host ''
    Write-Host "== $msg" -ForegroundColor Cyan
}
function Quiet($cmdline) {
    cmd /c "$cmdline >nul 2>&1"
    return $LASTEXITCODE -eq 0
}

Write-Host 'scbl-nx: builds the Switch NRO from your own copy of Splinter Cell Blacklist (Wii U, Europe)'

# the game: dropped onto this file, or chosen in a dialog
$Game = $env:SCBL_ARG
if (-not $Game) {
    Add-Type -AssemblyName System.Windows.Forms
    $owner = New-Object System.Windows.Forms.Form -Property @{ TopMost = $true }
    $dialog = New-Object System.Windows.Forms.OpenFileDialog
    $dialog.Title = 'Choose your Splinter Cell Blacklist disc image (.wux, .wud), or Blacklist.rpx in the extracted game'
    $dialog.Filter = 'Wii U disc image or Blacklist.rpx (*.wux;*.wud;Blacklist.rpx)|*.wux;*.wud;Blacklist.rpx|All files (*.*)|*.*'
    $picked = $dialog.ShowDialog($owner)
    $owner.Dispose()
    if ($picked -ne [System.Windows.Forms.DialogResult]::OK) { Fail 'no game chosen' }
    $Game = $dialog.FileName
}
if (-not (Test-Path -LiteralPath $Game)) { Fail "no such file or folder: $Game" }
$Game = (Resolve-Path -LiteralPath $Game).ProviderPath
# Blacklist.rpx stands for the extracted game's folder (code\Blacklist.rpx -> the folder holding code\)
if ((Split-Path -Leaf $Game) -ieq 'Blacklist.rpx') { $Game = Split-Path -Parent (Split-Path -Parent $Game) }
Write-Host "game: $Game"
# the folder that holds it (an image's keys lie beside it) is mounted; the game is named inside it
$Dir = Split-Path -Parent $Game
$Name = Split-Path -Leaf $Game

Step 'Docker'
if (-not (Get-Command docker -ErrorAction SilentlyContinue)) {
    Start-Process 'https://docs.docker.com/desktop/setup/install/windows-install/'
    Fail 'Docker Desktop is not installed. Its download page has just opened: install it, start it once, then run this again.'
}
if (-not (Quiet 'docker info')) {
    $desktop = Join-Path $env:ProgramFiles 'Docker\Docker\Docker Desktop.exe'
    if (Test-Path -LiteralPath $desktop) {
        Write-Host 'starting Docker Desktop, this can take a minute'
        Start-Process -FilePath $desktop
        for ($i = 0; $i -lt 90 -and -not (Quiet 'docker info'); $i++) { Start-Sleep -Seconds 2 }
    }
    if (-not (Quiet 'docker info')) { Fail 'Docker does not answer: start Docker Desktop, wait until it says it is running, then run this again.' }
}
Write-Host 'Docker is running'

Step "Builder image $Image"
Write-Host 'downloading it, or its updates (the first time is about 2 GB)'
docker pull $Image
if ($LASTEXITCODE -ne 0) {
    if (Quiet "docker image inspect $Image") { Write-Host 'could not check for updates, using the image already here' -ForegroundColor Yellow }
    else { Fail "could not download ${Image}: are you online?" }
}

New-Item -ItemType Directory -Force -Path $Out | Out-Null
$Out = (Resolve-Path -LiteralPath $Out).ProviderPath
$mounts = @('--mount', "type=bind,source=$Dir,target=/input,readonly",
            '--mount', "type=bind,source=$Out,target=/out",
            '-v', 'scbl-nx-cache:/cache')
$any = if ($env:SCBL_ANY_RELEASE) { $env:SCBL_ANY_RELEASE } else { '0' }
$jobs = if ($env:SCBL_JOBS) { $env:SCBL_JOBS } else { '' }
$key = if ($env:WIIU_COMMON_KEY) { $env:WIIU_COMMON_KEY } else { '' }

# the container runs as its own root: on Windows the files it makes in out\ belong to you either way
docker run --rm -t -e "SCBL_INPUT=$Name" -e "SCBL_ANY_RELEASE=$any" -e "SCBL_JOBS=$jobs" -e "WIIU_COMMON_KEY=$key" @mounts $Image
if ($LASTEXITCODE -ne 0) { Fail 'the build did not finish, the reason is above' }

Write-Host ''
Write-Host "Your SD card folder: $Out\switch" -ForegroundColor Green
if (Test-Path -LiteralPath (Join-Path $Out 'switch')) { Start-Process explorer.exe (Join-Path $Out 'switch') }
Finish 0
