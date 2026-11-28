param(
    [ValidateSet('build', 'test', 'stress', 'demo', 'benchmark', 'all')]
    [string]$Task = 'all',
    [string]$Compiler = 'g++',
    [string]$Python = 'python'
)
$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $PSScriptRoot
$buildDirectory = Join-Path $projectRoot 'build'
New-Item -ItemType Directory -Force -Path $buildDirectory | Out-Null
Push-Location $projectRoot
try {
    $compilerCommand = Get-Command $Compiler -ErrorAction Stop
    $compilerDirectory = Split-Path -Parent $compilerCommand.Source
    $originalPath = $env:PATH
    $env:PATH = $compilerDirectory + [IO.Path]::PathSeparator + $env:PATH
    $commonFlags = @('-std=c++17', '-O3', '-DNDEBUG', '-Wall', '-Wextra', '-Wpedantic',
                     '-Wconversion', '-Wshadow', '-pthread', '-Iinclude', '-Itests')
    $targets = @(
        @{Name='matching_cli'; Source='src/main.cpp'},
        @{Name='engine_tests'; Source='tests/engine_tests.cpp'},
        @{Name='property_tests'; Source='tests/property_tests.cpp'},
        @{Name='concurrency_tests'; Source='tests/concurrency_tests.cpp'},
        @{Name='engine_bench'; Source='benchmarks/benchmark.cpp'}
    )
    foreach ($target in $targets) {
        Write-Host "Building $($target.Name)..."
        & $Compiler @commonFlags 'src/engine.cpp' $target.Source '-o' (Join-Path $buildDirectory ($target.Name + '.exe'))
        if ($LASTEXITCODE -ne 0) { throw "Compilation failed: $($target.Name)" }
    }
    if ($Task -in @('test', 'stress', 'all')) {
        $testOptions = @('--build-dir', $buildDirectory)
        if ($Task -eq 'stress') { $testOptions += '--stress' }
        & $Python 'tests/run_tests.py' @testOptions
        if ($LASTEXITCODE -ne 0) { throw 'Correctness suites failed; see build/test-results.json' }
    }
    if ($Task -in @('demo', 'all')) {
        & (Join-Path $buildDirectory 'matching_cli.exe') 'data/demo.csv'
        if ($LASTEXITCODE -ne 0) { throw 'Demo failed' }
    }
    if ($Task -in @('benchmark', 'all')) {
        & (Join-Path $buildDirectory 'engine_bench.exe') '--json' (Join-Path $buildDirectory 'benchmark.json')
        if ($LASTEXITCODE -ne 0) { throw 'Benchmark failed' }
    }
} finally {
    if ($null -ne $originalPath) { $env:PATH = $originalPath }
    Pop-Location
}

