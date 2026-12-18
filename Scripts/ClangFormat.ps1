# MIT License

# Copyright (c) 2024 Jean Philippe & Contributors

# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:

# The above copyright notice and this permission notice shall be included in all
# copies or substantial portions of the Software.

# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
# SOFTWARE.

#Requires -PSEdition Core

param (
    [Parameter(Mandatory, HelpMessage = "The directory that contains source code to format")]
    [string]$SourceDirectory,

    [Parameter(HelpMessage = "Whether clang-format should only check if the source code is well-formatted")]
    [switch]$RunAsCheck
)

$ErrorActionPreference = "Stop"

. (Join-Path $PSScriptRoot Shared.ps1)

# Preserve fixture bytes, third-party patch context, and protocol XML.
$srcFiles = Get-ChildItem -Path $SourceDirectory -Recurse -File | Where-Object { $_.Name -notlike "CMakeLists*" -and $_.Name -ne ".DS_Store" -and $_.Name -notlike "*.cmake" -and $_.Name -notlike "*.json" -and $_.Name -notlike "*.scene" -and $_.Name -notlike "*.zematerial" -and $_.Name -notlike "*.spv" -and $_.Name -notlike "*.gz" -and $_.Name -notlike "*.png" -and $_.Name -notlike "*.md" -and $_.Name -notlike "*.mm" -and $_.Name -notlike "*.pdf" -and $_.Name -notlike "*.pptx" -and $_.Name -notlike "*.patch" -and $_.Name -notlike "*.xml"}

if ($srcFiles.Count -eq 0) {
    Write-Host "No source files found in the specified directory."
    return
}

$srcFiles = $srcFiles | ForEach-Object { $_.FullName }

Write-Host "Running clang-format on $SourceDirectory..."

[string[]] $clangFormatArgument = "-i", "--ferror-limit=0", "-fallback-style=none", "--style=file"

if ($RunAsCheck) {
    $clangFormatArgument += "--dry-run", "--Werror"
}

$clangFormatProgram = Find-ClangFormat

function Invoke-ClangFormat {
    param (
        [Parameter(Mandatory)]
        [string[]]$Files
    )

    & $clangFormatProgram @clangFormatArgument @Files

    if ($LASTEXITCODE -ne 0) {
        throw "clang-format failed formatting source with exit code '$LASTEXITCODE'"
    }
}

# Windows limits a process command line to 32 KiB. Invoke clang-format in
# bounded batches so large source trees can be checked by CI.
$maximumArgumentLength = 24KB
$currentArgumentLength = 0
$batch = [System.Collections.Generic.List[string]]::new()

foreach ($srcFile in $srcFiles) {
    $nextArgumentLength = $currentArgumentLength + $srcFile.Length + 3

    if ($batch.Count -gt 0 -and $nextArgumentLength -gt $maximumArgumentLength) {
        Invoke-ClangFormat -Files $batch.ToArray()
        $batch.Clear()
        $currentArgumentLength = 0
    }

    $batch.Add($srcFile)
    $currentArgumentLength += $srcFile.Length + 3
}

if ($batch.Count -gt 0) {
    Invoke-ClangFormat -Files $batch.ToArray()
}

Write-Host "clang-format source formatting succeeded"
