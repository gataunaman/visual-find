param([switch]$Test, [switch]$Package)
$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
Push-Location $PSScriptRoot
try {
    $compiler = Get-Command g++.exe -ErrorAction SilentlyContinue
    if (-not $compiler) { throw 'Install MSYS2 mingw-w64-x86_64-gcc and add C:\msys64\mingw64\bin to PATH. See README.md.' }
    $resourceCompiler = Get-Command windres.exe -ErrorAction Stop
    $version = '2.0.250303.1'
    New-Item -ItemType Directory -Force -Path '.tools','build','dist\VisualFind' | Out-Null
    $projectionTool = '.tools\cppwinrt\bin\cppwinrt.exe'
    if (-not (Test-Path -LiteralPath $projectionTool)) {
        $url = "https://api.nuget.org/v3-flatcontainer/microsoft.windows.cppwinrt/$version/microsoft.windows.cppwinrt.$version.nupkg"
        & curl.exe --fail --location --retry 2 --connect-timeout 15 --max-time 90 $url --output '.tools\cppwinrt.zip'
        if ($LASTEXITCODE -ne 0) { throw 'Could not download Microsoft C++/WinRT. Internet access is needed only for this build dependency.' }
        Expand-Archive -LiteralPath '.tools\cppwinrt.zip' -DestinationPath '.tools\cppwinrt' -Force
    }
    if (-not (Test-Path -LiteralPath 'build\generated\winrt\Windows.Media.Ocr.h')) {
        & $projectionTool -input "$env:WINDIR\System32\WinMetadata" -output 'build\generated' -include Windows.Media.Ocr Windows.Graphics.Imaging Windows.Globalization Windows.Foundation
        if ($LASTEXITCODE -ne 0) { throw 'C++/WinRT projection generation failed.' }
    }
    $common = @('-std=c++20','-O2','-fno-strict-aliasing','-Wall','-Wextra','-Wno-missing-field-initializers',
        '-D_WIN32_WINNT=0x0A00','-DWINVER=0x0A00','-DNOMINMAX','-DUNICODE','-D_UNICODE',
        '-Ibuild\generated','-static','-static-libgcc','-static-libstdc++')
    $libraries = @('-lwindowsapp','-lole32','-loleacc','-loleaut32','-luuid','-lgdi32','-luser32','-lnormaliz','-ldwmapi','-lcomctl32','-lshell32','-lpsapi')
    & $resourceCompiler.Source -I src src\app.rc -o build\resources.o
    if ($LASTEXITCODE -ne 0) { throw 'Resource compilation failed.' }
    & $compiler.Source @common src\app.cpp build\resources.o -o dist\VisualFind\VisualFind.exe -municode -mwindows -s @libraries
    if ($LASTEXITCODE -ne 0) { throw 'Application compilation failed.' }
    & $compiler.Source @common tests\search_tests.cpp -o build\search-tests.exe -lnormaliz -loleacc -loleaut32 -lole32 -luuid -luser32 -lgdi32
    if ($LASTEXITCODE -ne 0) { throw 'Test compilation failed.' }
    & $compiler.Source @common tests\model_tests.cpp -o build\model-tests.exe -lnormaliz -luser32
    if ($LASTEXITCODE -ne 0) { throw 'Model test compilation failed.' }
    if (Test-Path -LiteralPath 'tests\progress_tests.cpp') {
        & $compiler.Source @common tests\progress_tests.cpp -o build\progress-tests.exe -lnormaliz -luser32
        if ($LASTEXITCODE -ne 0) { throw 'Progress test compilation failed.' }
    }
    if (Test-Path -LiteralPath 'tests\merge_tests.cpp') {
        & $compiler.Source @common tests\merge_tests.cpp -o build\merge-tests.exe -lnormaliz -luser32
        if ($LASTEXITCODE -ne 0) { throw 'Merge test compilation failed.' }
    }
    if (Test-Path -LiteralPath 'tests\targeting_tests.cpp') {
        & $compiler.Source @common tests\targeting_tests.cpp -o build\targeting-tests.exe -lnormaliz -luser32
        if ($LASTEXITCODE -ne 0) { throw 'Targeting test compilation failed.' }
    }
    if (Test-Path -LiteralPath 'tests\control_reader_tests.cpp') {
        & $compiler.Source @common tests\control_reader_tests.cpp -o build\control-reader-tests.exe -lnormaliz -luser32 -lcomctl32 -lole32 -loleaut32 -luuid -lgdi32
        if ($LASTEXITCODE -ne 0) { throw 'Control reader test compilation failed.' }
    }
    if (Test-Path -LiteralPath 'tests\alignment_tests.cpp') {
        & $compiler.Source @common tests\alignment_tests.cpp -o build\alignment-tests.exe
        if ($LASTEXITCODE -ne 0) { throw 'Alignment test compilation failed.' }
    }
    if (Test-Path -LiteralPath 'tests\scan_tests.cpp') {
        & $compiler.Source @common tests\scan_tests.cpp -o build\scan-tests.exe -lnormaliz -luser32
        if ($LASTEXITCODE -ne 0) { throw 'Scan test compilation failed.' }
    }
    if (Test-Path -LiteralPath 'tests\p0_tests.cpp') {
        & $compiler.Source @common tests\p0_tests.cpp -o build\p0-tests.exe -lnormaliz -luser32
        if ($LASTEXITCODE -ne 0) { throw 'P0 test compilation failed.' }
    }
    if (Test-Path -LiteralPath 'tests\raster_replay_tests.cpp') {
        & $compiler.Source @common tests\raster_replay_tests.cpp -o build\raster-replay-tests.exe -lnormaliz -luser32
        if ($LASTEXITCODE -ne 0) { throw 'Raster replay test compilation failed.' }
    }
    if (Test-Path -LiteralPath 'tests\app_selection_tests.cpp') {
        & $compiler.Source @common tests\app_selection_tests.cpp -o build\app-selection-tests.exe -lnormaliz -luser32
        if ($LASTEXITCODE -ne 0) { throw 'App selection test compilation failed.' }
    }
    if (Test-Path -LiteralPath 'tests\live_update_tests.cpp') {
        & $compiler.Source @common tests\live_update_tests.cpp -o build\live-update-tests.exe -lnormaliz -luser32
        if ($LASTEXITCODE -ne 0) { throw 'Live update test compilation failed.' }
    }
    if (Test-Path -LiteralPath 'tests\fuzzy_order_scheduler_tests.cpp') {
        & $compiler.Source @common tests\fuzzy_order_scheduler_tests.cpp -o build\fuzzy-order-scheduler-tests.exe -lnormaliz -luser32
        if ($LASTEXITCODE -ne 0) { throw 'Fuzzy, reading-order and scheduler test compilation failed.' }
    }
    if (Test-Path -LiteralPath 'tests\p3_query_tests.cpp') {
        & $compiler.Source @common tests\p3_query_tests.cpp -o build\p3-query-tests.exe -lnormaliz -luser32
        if ($LASTEXITCODE -ne 0) { throw 'P3 query test compilation failed.' }
    }
    if (Test-Path -LiteralPath 'tests\p3_complex_tests.cpp') {
        & $compiler.Source @common tests\p3_complex_tests.cpp -o build\p3-complex-tests.exe -lnormaliz -luser32
        if ($LASTEXITCODE -ne 0) { throw 'P3 complex-target test compilation failed.' }
    }
    if (Test-Path -LiteralPath 'tests\p4_retrieval_tests.cpp') {
        & $compiler.Source @common tests\p4_retrieval_tests.cpp -o build\p4-retrieval-tests.exe -lnormaliz -luser32
        if ($LASTEXITCODE -ne 0) { throw 'P4 retrieval test compilation failed.' }
    }
    if (Test-Path -LiteralPath 'tests\raster_workflow.cpp') {
        & $compiler.Source @common tests\raster_workflow.cpp -o build\raster-workflow.exe -s @libraries
        if ($LASTEXITCODE -ne 0) { throw 'Raster workflow probe compilation failed.' }
    }
    if (Test-Path -LiteralPath 'tests\benchmark.cpp') {
        & $compiler.Source @common tests\benchmark.cpp build\resources.o -o build\VisualFind.Bench.exe -s @libraries
        if ($LASTEXITCODE -ne 0) { throw 'Benchmark compilation failed.' }
    }
    if (Test-Path -LiteralPath 'tests\app_probe.cpp') {
        & $compiler.Source @common tests\app_probe.cpp -o build\app-probe.exe -s @libraries
        if ($LASTEXITCODE -ne 0) { throw 'Application compatibility probe compilation failed.' }
    }
    if (Test-Path -LiteralPath 'tests\desktop_workflow.cpp') {
        & $compiler.Source @common tests\desktop_workflow.cpp -o build\desktop-workflow.exe -s @libraries
        if ($LASTEXITCODE -ne 0) { throw 'Desktop workflow probe compilation failed.' }
    }
    if (Test-Path -LiteralPath 'tests\native_workflow.cpp') {
        & $compiler.Source @common tests\native_workflow.cpp -o build\native-workflow.exe -s @libraries
        if ($LASTEXITCODE -ne 0) { throw 'Native workflow probe compilation failed.' }
    }
    if (Test-Path -LiteralPath 'tests\control_workflow.cpp') {
        & $compiler.Source @common tests\control_workflow.cpp -o build\control-workflow.exe -s @libraries
        if ($LASTEXITCODE -ne 0) { throw 'Control workflow probe compilation failed.' }
    }
    if ($Test) {
        & '.\build\search-tests.exe'
        if ($LASTEXITCODE -ne 0) { throw 'Search tests failed.' }
        & '.\build\model-tests.exe'
        if ($LASTEXITCODE -ne 0) { throw 'Model tests failed.' }
        if (Test-Path -LiteralPath '.\build\progress-tests.exe') {
            & '.\build\progress-tests.exe'
            if ($LASTEXITCODE -ne 0) { throw 'Progress tests failed.' }
        }
        if (Test-Path -LiteralPath '.\build\merge-tests.exe') {
            & '.\build\merge-tests.exe'
            if ($LASTEXITCODE -ne 0) { throw 'Merge tests failed.' }
        }
        if (Test-Path -LiteralPath '.\build\targeting-tests.exe') {
            & '.\build\targeting-tests.exe'
            if ($LASTEXITCODE -ne 0) { throw 'Targeting tests failed.' }
        }
        if (Test-Path -LiteralPath '.\build\control-reader-tests.exe') {
            & '.\build\control-reader-tests.exe'
            if ($LASTEXITCODE -ne 0) { throw 'Control reader tests failed.' }
        }
        if (Test-Path -LiteralPath '.\build\alignment-tests.exe') {
            & '.\build\alignment-tests.exe'
            if ($LASTEXITCODE -ne 0) { throw 'Alignment tests failed.' }
        }
        if (Test-Path -LiteralPath '.\build\scan-tests.exe') {
            & '.\build\scan-tests.exe'
            if ($LASTEXITCODE -ne 0) { throw 'Scan tests failed.' }
        }
        if (Test-Path -LiteralPath '.\build\p0-tests.exe') {
            & '.\build\p0-tests.exe'
            if ($LASTEXITCODE -ne 0) { throw 'P0 tests failed.' }
        }
        if (Test-Path -LiteralPath '.\build\raster-replay-tests.exe') {
            & '.\build\raster-replay-tests.exe'
            if ($LASTEXITCODE -ne 0) { throw 'Raster replay tests failed.' }
        }
        if (Test-Path -LiteralPath '.\build\app-selection-tests.exe') {
            & '.\build\app-selection-tests.exe'
            if ($LASTEXITCODE -ne 0) { throw 'App selection tests failed.' }
        }
        if (Test-Path -LiteralPath '.\build\live-update-tests.exe') {
            & '.\build\live-update-tests.exe'
            if ($LASTEXITCODE -ne 0) { throw 'Live update tests failed.' }
        }
        if (Test-Path -LiteralPath '.\build\fuzzy-order-scheduler-tests.exe') {
            & '.\build\fuzzy-order-scheduler-tests.exe'
            if ($LASTEXITCODE -ne 0) { throw 'Fuzzy, reading-order and scheduler tests failed.' }
        }
        if (Test-Path -LiteralPath '.\build\p3-query-tests.exe') {
            & '.\build\p3-query-tests.exe'
            if ($LASTEXITCODE -ne 0) { throw 'P3 query tests failed.' }
        }
        if (Test-Path -LiteralPath '.\build\p3-complex-tests.exe') {
            & '.\build\p3-complex-tests.exe'
            if ($LASTEXITCODE -ne 0) { throw 'P3 complex-target tests failed.' }
        }
        if (Test-Path -LiteralPath '.\build\p4-retrieval-tests.exe') {
            & '.\build\p4-retrieval-tests.exe'
            if ($LASTEXITCODE -ne 0) { throw 'P4 retrieval tests failed.' }
        }
    }
    if ($Package) {
        Copy-Item -LiteralPath 'README.md','LICENSE' -Destination 'dist\VisualFind'
        Copy-Item -LiteralPath 'docs' -Destination 'dist\VisualFind' -Recurse -Force
        Copy-Item -LiteralPath 'licenses' -Destination 'dist\VisualFind' -Recurse -Force
        Compress-Archive -Path 'dist\VisualFind' -DestinationPath 'dist\VisualFind-1.0.0-win-x64.zip' -Force
    }
    Write-Output 'Built dist\VisualFind\VisualFind.exe'
} finally { Pop-Location }
