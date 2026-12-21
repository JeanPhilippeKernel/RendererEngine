# Helpers for the opt-in clang-tidy build and analysis.

function Invoke-ClangTidyAnalysis {
    param(
        [string] $Platform,
        [string] $Root,
        [string] $Architecture,
        [string] $CMake,
        [string] $Base,
        [bool] $RunBuilds,
        [bool] $DebugBuilt
    )

    if ($Platform -notin @('Linux', 'Darwin')) {
        throw 'Clang-tidy integration currently supports Linux and macOS. On Windows, use the documented Python wrapper with a Ninja compilation database.'
    }
    if ($Platform -eq 'Linux' -and $Architecture -ne 'x64') {
        throw 'Clang-tidy currently requires the Linux x64 Debug preset.'
    }
    $python = Get-Command python3 -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if (-not $python) {
        throw 'Python 3 was not found. Install Python 3 and add python3 to PATH.'
    }
    $tidy = Find-ClangTidy22
    $extraArguments = @()
    if ($Platform -eq 'Linux') {
        $buildDirectory = Join-Path $Root 'Result.Linux.x64.Debug'
        if ($RunBuilds -and -not $DebugBuilt) {
            throw 'Clang-tidy requires the Linux Debug build. Include Debug in -Configurations, or use -RunBuilds:$false with an existing Debug build.'
        }
    }
    else {
        $buildDirectory = Join-Path $Root "Result.Darwin.$Architecture.ClangTidy.Debug"
        if ($RunBuilds) {
            if (-not (Get-Command ninja -CommandType Application -ErrorAction SilentlyContinue)) {
                throw 'Ninja was not found. Install it (brew install ninja) and add it to PATH.'
            }
            $osxArchitecture = if ($Architecture -eq 'arm64') { 'arm64' } else { 'x86_64' }
            $configureArguments = @('--preset', 'BaseOptions', '-S', $Root, '-B', $buildDirectory,
                '-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Debug', '-DCMAKE_EXPORT_COMPILE_COMMANDS=ON',
                "-DCMAKE_OSX_ARCHITECTURES=$osxArchitecture", '-DBUILD_FRAMEWORK=ON',
                '-DZENGINE_INSTALL_GIT_HOOKS=OFF', "-DCMAKE_INSTALL_PREFIX=$buildDirectory/install")
            & $CMake @configureArguments
            if ($LASTEXITCODE -ne 0) { throw "Clang-tidy CMake configuration failed with exit code $LASTEXITCODE." }
            & $CMake --build $buildDirectory --parallel ([Environment]::ProcessorCount)
            if ($LASTEXITCODE -ne 0) { throw "Clang-tidy build failed with exit code $LASTEXITCODE." }
        }
        $sdk = & xcrun --sdk macosx --show-sdk-path
        if ($LASTEXITCODE -ne 0 -or -not $sdk) {
            throw 'Could not locate the macOS SDK. Install or select Xcode command line tools.'
        }
        $extraArguments = @('--extra-arg=-isystem', "--extra-arg=$sdk/usr/include/c++/v1", '--extra-arg=-isysroot', "--extra-arg=$sdk")
    }
    $database = Join-Path $buildDirectory 'compile_commands.json'
    if (-not (Test-Path $database -PathType Leaf)) {
        throw "Missing compilation database: $database. Run a Debug build with -RunClangTidy first."
    }
    $arguments = @((Join-Path $Root 'Scripts/ClangTidyDiff.py'), '--base', $Base, '--build-dir', $buildDirectory, '--clang-tidy', $tidy) + $extraArguments
    Push-Location $Root
    try {
        & $python.Source @arguments
        if ($LASTEXITCODE -ne 0) { throw "Clang-tidy analysis failed or reported findings (exit code $LASTEXITCODE)." }
    }
    finally {
        Pop-Location
    }
}
