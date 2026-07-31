param(
    [switch]$SkipBootstrap,
    [switch]$NoTests
)

$ErrorActionPreference = 'Stop'
$ProjectRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$ToolVersion = '20260616'
$ToolArchiveName = "llvm-mingw-$ToolVersion-ucrt-x86_64.zip"
$ToolArchiveSha256 = 'b9b68a4d276e16fa25802aaba458e4638f64b3884c290aaccdc2d87083b6ca35'
$ToolDirectory = Join-Path $ProjectRoot ".tools\llvm-mingw-$ToolVersion-ucrt-x86_64"
$ToolArchive = Join-Path $ProjectRoot ".tools\$ToolArchiveName"
$ToolUrl = "https://github.com/mstorsjo/llvm-mingw/releases/download/$ToolVersion/$ToolArchiveName"

function Resolve-Tool([string]$Name) {
    $prefixed = Join-Path $ToolDirectory "bin\x86_64-w64-mingw32-$Name.exe"
    if (Test-Path -LiteralPath $prefixed) { return $prefixed }
    $plain = Join-Path $ToolDirectory "bin\$Name.exe"
    if (Test-Path -LiteralPath $plain) { return $plain }
    throw "Compiler tool not found: $Name"
}

if (-not (Test-Path -LiteralPath (Join-Path $ToolDirectory 'bin'))) {
    if ($SkipBootstrap) { throw "LLVM-MinGW is missing at $ToolDirectory" }
    New-Item -ItemType Directory -Force -Path (Split-Path -Parent $ToolArchive) | Out-Null
    if (-not (Test-Path -LiteralPath $ToolArchive)) {
        Write-Host "Downloading LLVM-MinGW $ToolVersion..."
        Invoke-WebRequest -Uri $ToolUrl -OutFile $ToolArchive -UseBasicParsing
    }
    $actualHash = (Get-FileHash -LiteralPath $ToolArchive -Algorithm SHA256).Hash.ToLowerInvariant()
    if ($actualHash -ne $ToolArchiveSha256) {
        throw "Toolchain checksum mismatch. Expected $ToolArchiveSha256, got $actualHash"
    }
    Write-Host 'Extracting compiler toolchain...'
    Expand-Archive -LiteralPath $ToolArchive -DestinationPath (Split-Path -Parent $ToolDirectory) -Force
}

$Cc = Resolve-Tool 'clang'
$Cxx = Resolve-Tool 'clang++'
$Strip = Resolve-Tool 'llvm-strip'
$BuildDirectory = Join-Path $ProjectRoot 'build'
$DistDirectory = Join-Path $ProjectRoot 'dist'
New-Item -ItemType Directory -Force -Path $BuildDirectory,$DistDirectory | Out-Null
$ObsoleteSample = Join-Path $DistDirectory 'sample-usage.json'
if (Test-Path -LiteralPath $ObsoleteSample) { Remove-Item -LiteralPath $ObsoleteSample -Force }

$Common = @(
    '--target=x86_64-w64-mingw32',
    '-O2', '-DNDEBUG', '-DUNICODE', '-D_UNICODE', '-DWINVER=0x0A00', '-D_WIN32_WINNT=0x0A00',
    '-ffunction-sections', '-fdata-sections', '-fno-exceptions', '-fno-rtti',
    '-finput-charset=UTF-8', '-Wall', '-Wextra', '-Wpedantic',
    "-I$ProjectRoot\src", "-I$ProjectRoot\vendor\yyjson"
)

function Invoke-Compiler([string]$Tool, [string[]]$Arguments) {
    & $Tool @Arguments
    if ($LASTEXITCODE -ne 0) { throw "Compiler exited with code $LASTEXITCODE" }
}

Write-Host 'Compiling yyjson...'
Invoke-Compiler $Cc ($Common + @('-std=c11', '-c', "$ProjectRoot\vendor\yyjson\yyjson.c", '-o', "$BuildDirectory\yyjson.o"))
Write-Host 'Compiling core...'
Invoke-Compiler $Cxx ($Common + @('-std=c++20', '-c', "$ProjectRoot\src\core.cpp", '-o', "$BuildDirectory\core.o"))
Write-Host 'Compiling data providers...'
Invoke-Compiler $Cxx ($Common + @('-std=c++20', '-c', "$ProjectRoot\src\data_provider.cpp", '-o', "$BuildDirectory\data_provider.o"))
Write-Host 'Compiling native card...'
Invoke-Compiler $Cxx ($Common + @('-std=c++20', '-c', "$ProjectRoot\src\main.cpp", '-o', "$BuildDirectory\main.o"))

$ExePath = Join-Path $DistDirectory 'CodexUsageCard.exe'
Invoke-Compiler $Cxx @(
    '--target=x86_64-w64-mingw32', '-municode', '-mwindows', '-static', '-static-libgcc', '-static-libstdc++',
    '-Wl,--gc-sections', '-Wl,--subsystem,windows',
    "$BuildDirectory\main.o", "$BuildDirectory\data_provider.o", "$BuildDirectory\core.o", "$BuildDirectory\yyjson.o",
    '-lgdiplus', '-ldwmapi', '-lshell32', '-lshlwapi', '-lole32', '-lcomctl32', '-ladvapi32', '-luser32', '-lgdi32',
    '-o', $ExePath
)
& $Strip $ExePath
if ($LASTEXITCODE -ne 0) { throw "Strip failed with code $LASTEXITCODE" }

if (-not $NoTests) {
    $TestPath = Join-Path $BuildDirectory 'core_tests.exe'
    Write-Host 'Building and running core tests...'
    Invoke-Compiler $Cxx @(
        '--target=x86_64-w64-mingw32', '-std=c++20', '-O2', '-DUNICODE', '-D_UNICODE',
        "-I$ProjectRoot\src", "-I$ProjectRoot\vendor\yyjson",
        "$ProjectRoot\tests\core_tests.cpp", "$BuildDirectory\core.o", "$BuildDirectory\yyjson.o",
        '-static', '-static-libgcc', '-static-libstdc++', '-o', $TestPath
    )
    & $TestPath
    if ($LASTEXITCODE -ne 0) { throw "Tests failed with code $LASTEXITCODE" }
}

Copy-Item -LiteralPath (Join-Path $ProjectRoot 'README.md') -Destination $DistDirectory -Force
Copy-Item -LiteralPath (Join-Path $ProjectRoot 'THIRD_PARTY_NOTICES.md') -Destination $DistDirectory -Force

$PortableZip = Join-Path $DistDirectory 'CodexUsageCard-portable.zip'
$SourceZip = Join-Path $DistDirectory 'CodexUsageCard-source.zip'
if (Test-Path -LiteralPath $PortableZip) { Remove-Item -LiteralPath $PortableZip -Force }
if (Test-Path -LiteralPath $SourceZip) { Remove-Item -LiteralPath $SourceZip -Force }
Compress-Archive -LiteralPath @(
    $ExePath,
    (Join-Path $DistDirectory 'README.md'),
    (Join-Path $DistDirectory 'THIRD_PARTY_NOTICES.md')
) -DestinationPath $PortableZip -CompressionLevel Optimal
Compress-Archive -LiteralPath @(
    (Join-Path $ProjectRoot 'src'),
    (Join-Path $ProjectRoot 'tests'),
    (Join-Path $ProjectRoot 'scripts'),
    (Join-Path $ProjectRoot 'vendor'),
    (Join-Path $ProjectRoot 'reference'),
    (Join-Path $ProjectRoot 'build.ps1'),
    (Join-Path $ProjectRoot 'README.md'),
    (Join-Path $ProjectRoot 'THIRD_PARTY_NOTICES.md'),
    (Join-Path $ProjectRoot 'design-qa.md'),
    (Join-Path $ProjectRoot 'verification.md')
) -DestinationPath $SourceZip -CompressionLevel Optimal

$size = (Get-Item -LiteralPath $ExePath).Length
Write-Host "Built $ExePath ($([math]::Round($size / 1MB, 2)) MB)"
