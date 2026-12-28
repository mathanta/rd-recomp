# Builds the PC port from your own copy of the game. setup.cmd runs this for you.
param([Parameter(Mandatory = $true)][string]$Disc)

$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot
$Steps = 9
$script:Step = 0

function Step($name) { $script:Step++; Write-Output "STEP $($script:Step)/${Steps}: $name" }

# Run a program and stop if it fails. Its messages on stderr are not failures by themselves.
function Run([string]$exe, [string[]]$arguments) {
    $ErrorActionPreference = 'Continue'
    & $exe @arguments 2>&1 | ForEach-Object { "$_" }
    if ($LASTEXITCODE -ne 0) { throw "$exe failed (exit code $LASTEXITCODE)" }
}

function Get-Source($dir, $url, $commit, $patch) {
    $done = Join-Path $dir '.por-patched'
    $want = (Get-FileHash $patch).Hash
    if ((Test-Path $done) -and ((Get-Content $done) -eq $want)) { return }
    if (-not (Test-Path (Join-Path $dir '.git'))) { Run git @('clone', '-c', 'core.autocrlf=false', $url, $dir) }
    Run git @('-C', $dir, 'reset', '--hard', $commit)
    Run git @('-C', $dir, 'clean', '-fdq', '-e', 'build', '-e', 'third_party')
    Run git @('-C', $dir, 'apply', '--whitespace=nowarn', $patch)
    Set-Content $done $want
}

# Download a file once, and refuse it unless it is exactly the expected one.
function Get-Checked($url, $path, $hash) {
    if (Test-Path $path) { return }
    [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    $ProgressPreference = 'SilentlyContinue'
    Invoke-WebRequest -UseBasicParsing -OutFile "$path.tmp" $url
    if ((Get-FileHash "$path.tmp").Hash -ne $hash) { throw "The download from $url does not match the expected file." }
    Move-Item "$path.tmp" $path
}

# Put the Visual Studio compiler, CMake and Ninja on the path.
function Enter-Compiler {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) { throw 'Visual Studio Build Tools are not installed.' }
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { throw 'The C++ part of Visual Studio Build Tools is not installed.' }
    cmd /c "`"$vs\VC\Auxiliary\Build\vcvars64.bat`" >nul && set" | ForEach-Object {
        $name, $value = $_ -split '=', 2
        if ($value) { Set-Item -Path "env:$name" -Value $value }
    }
    foreach ($tool in 'git', 'cmake', 'ninja') {
        if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { throw "$tool was not found." }
    }
}

try {
    $Disc = (Resolve-Path -LiteralPath $Disc).Path
    Set-Location -LiteralPath $Root

    Step 'Checking tools'
    Enter-Compiler
    New-Item -ItemType Directory -Force (Join-Path $Root 'out') | Out-Null
    $dtk = Join-Path $Root 'out\dtk.exe'
    Get-Checked 'https://github.com/encounter/decomp-toolkit/releases/download/v1.9.1/dtk-windows-x86_64.exe' $dtk '1782C628BBD13DC4ECD831AB33D96D5C818E7331942A89A7D344BFD148C78F6A'
    # A private Python with the libraries the menu art step uses.
    $python = Join-Path $Root 'out\venv\Scripts\python.exe'
    if (-not (Test-Path $python)) { Run py @('-3', '-m', 'venv', 'out\venv') }
    Run $python @('-m', 'pip', 'install', '--quiet', '--disable-pip-version-check', 'numpy', 'pillow')
    $env:PYTHONDONTWRITEBYTECODE = '1'

    Step 'Reading your disc'
    $dol = Join-Path $Root 'game\sys\main.dol'
    if (-not (Test-Path $dol)) { Run $dtk @('disc', 'extract', $Disc, 'game') }
    if ((Get-FileHash $dol -Algorithm SHA1).Hash -ne 'D1B8DEABFEC5A96BF38945665FFE203867612C1C') {
        Remove-Item -Recurse -Force (Join-Path $Root 'game')
        throw 'This is not the supported disc: Fire Emblem: Radiant Dawn, USA (RFEE01).'
    }

    # A finished game is not compiled again unless the port's own files change (handy if a later step fails).
    $sources = Get-ChildItem aurora_port, patches, config, tools -Recurse -File | Sort-Object FullName
    $stamp = ($sources | ForEach-Object { (Get-FileHash $_.FullName).Hash }) -join ''
    $built = Join-Path $Root 'out\built.txt'
    if ((Test-Path 'play\RadiantDawn.exe') -and (Test-Path $built) -and ((Get-Content $built) -eq $stamp)) {
        Write-Output 'The game is already compiled.'
        $script:Step = 8
    }
    else {
        Step 'Downloading the open source parts'
        Get-Source (Join-Path $Root 'NWiiRecomp') 'https://github.com/BlackLineInteractive/NWiiRecomp' '595f176' (Join-Path $Root 'patches\nwiirecomp.patch')
        Get-Source (Join-Path $Root 'aurora.A1tW') 'https://github.com/encounter/aurora' 'f77492f' (Join-Path $Root 'patches\aurora.patch')

        Step 'Building the translator'
        Run cmake @('-S', 'NWiiRecomp', '-B', 'NWiiRecomp/build', '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_POLICY_VERSION_MINIMUM=3.5')
        Run ninja @('-C', 'NWiiRecomp/build', 'nwiirecomp')

        Step 'Translating the game'
        if (Test-Path export-aurora) { Remove-Item -Recurse -Force export-aurora }
        $env:POR_AURORA = '1'   # keep the game's own graphics code
        Run '.\NWiiRecomp\build\nWiiRecomp\nwiirecomp.exe' @('config/recomp.toml')

        Step 'Applying the port fixes'
        foreach ($script in 'postgen.py', 'fastdispatch.py', 'flatdispatch.py') {   # order matters
            Run $python @('-I', '-X', 'utf8', "tools\$script", $Root)
        }

        Step 'Compiling the PC version (this is the long one)'
        Run cmake @('-S', 'aurora_port', '-B', 'build', '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release', '-DCMAKE_POLICY_VERSION_MINIMUM=3.5')
        Run ninja @('-C', 'build')

        Step 'Putting the game together'
        New-Item -ItemType Directory -Force play | Out-Null
        Copy-Item build\RadiantDawn.exe play -Force
        Get-ChildItem build -Recurse -Filter *.dll | Copy-Item -Destination play -Force
        Copy-Item config\config.toml play -Force
        Set-Content $built $stamp
    }

    Step 'Making the port menu'
    Run $python @('tools\assets\menu_art.py', 'game', 'play')

    Write-Output 'DONE'
}
catch {
    Write-Output "ERROR: $($_.Exception.Message)"
    exit 1
}
