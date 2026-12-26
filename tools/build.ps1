$ErrorActionPreference = 'Stop'
Set-Location (Split-Path $PSScriptRoot -Parent)
$ocfCommit = 'aff886fcde4e0ae32c856ba2fb00529157a8ad2d'
if (!(Test-Path 'vendor/ocf/.git')) {
    git clone --branch v26.09 --depth 1 https://github.com/Open-CAS/ocf.git vendor/ocf
    if ($LASTEXITCODE) { throw 'OCF checkout failed' }
}
$actualCommit = git -C vendor/ocf rev-parse HEAD
if ($actualCommit -ne $ocfCommit) { throw 'Unexpected OCF version' }
python tools/bootstrap.py
if ($LASTEXITCODE) { throw 'Source preparation failed' }
cmake -S . -B build -G 'MinGW Makefiles' -DCMAKE_C_COMPILER=gcc -DCMAKE_BUILD_TYPE=Debug
if ($LASTEXITCODE) { throw 'Configure failed' }
cmake --build build -j 8
if ($LASTEXITCODE) { throw 'Build failed' }
ctest --test-dir build --output-on-failure
if ($LASTEXITCODE) { throw 'Tests failed' }
