# Run the Windows console workflow with disposable records.
$ErrorActionPreference = 'Stop'
$work = Join-Path $PSScriptRoot ('.boardmate-test-' + [guid]::NewGuid())
New-Item -ItemType Directory -Path $work | Out-Null

function Invoke-BoardMate([string[]]$Lines) {
    $result = $Lines | .\boardMate.exe
    if ($LASTEXITCODE -ne 0) { throw "BoardMate exited with $LASTEXITCODE" }
    return ($result -join [Environment]::NewLine)
}

function Assert-Contains([string]$Actual, [string]$Expected) {
    if (!$Actual.Contains($Expected)) { throw "Missing '$Expected' in $Actual" }
}

Push-Location $work
try {
    gcc -std=c11 -Wall -Wextra -Werror -pedantic ..\boardMate.c -o boardMate.exe
    if ($LASTEXITCODE -ne 0) { throw 'Build failed' }

    $result = Invoke-BoardMate @(
        '9', '5', '2024-02'
        '2', '2', '101', '1', '0', '2', '1'
        '3', '101', 'Bad|Name', 'Test Tenant', '2024-02-01', '0'
        '4', '1', '2023-02-29', '2024-02-29'
        '3', '101', 'Overlap', '2024-02-29', '0'
        '3', '102', 'Second', '2024-02-16', '0'
        '3', '102', 'Third', '2024-02-16', '0'
        '0'
    )
    Assert-Contains $result 'Post a monthly bill first.'
    Assert-Contains $result 'No occupants'
    Assert-Contains $result 'Enter a valid date'
    Assert-Contains $result 'Room full'

    # 60 weighted days, 60 metered kWh, 10 common kWh, 30 unmetered kWh.
    $result = Invoke-BoardMate @(
        '5', '2024-02', '1', '2', '0', '100', '5', '50', '7', '120', '60', '30', '60'
        '110', '60', '10', '1'
        '5', '2024-02', '4', '2', '2024-02-27', '0'
    )
    Assert-Contains $result 'Loaded 2 room(s), 3 tenant(s)'
    Assert-Contains $result 'Enter 0 to 100.00'
    Assert-Contains $result 'Test Tenant  101  29  1  249.00  30.00  279.00'
    Assert-Contains $result 'Second  102  14  2  219.20  16.00  235.20'
    Assert-Contains $result 'Third  102  14  0  191.80  14.00  205.80'
    Assert-Contains $result 'Already posted'
    Assert-Contains $result 'conflicts with posted bill'

    $result = Invoke-BoardMate @('7', '2024-02', '2', '2024-03-01', '-0.01', '235.21', '35.20', '1', '0')
    Assert-Contains $result 'Payment #1 saved. Balance: 200.00'
    $result = Invoke-BoardMate @(
        '6', '2', '7', '2024-02', '2', '2024-03-02', '200', '1'
        '5', '2024-12', '0', '0', '80', '5', '0', '20', '0', '10', '100', '60', '1'
        '0'
    )
    Assert-Contains $result 'Outstanding balance: 200.00'
    $result = Invoke-BoardMate @('8', '2024-02', '2', '9', '0')
    Assert-Contains $result 'Forecast 2025-01'
    Assert-Contains $result 'Estimated total: 620.00'
    $receipt = Get-Content -Raw receipt-2024-02-2.txt
    Assert-Contains $receipt 'Your share of room usage: 16 of 30 weighted days'
    Assert-Contains $receipt 'Your share of common usage, fixed charge and water: 16 of 60 weighted days'
    Assert-Contains $receipt 'Your electricity including common usage: 34.667 kWh'
    Assert-Contains $receipt 'Payment #1  2024-03-01  35.20'
    Assert-Contains $receipt 'Payment #2  2024-03-02  200.00'
    Assert-Contains $receipt 'PAID IN FULL'

    # Zero power, a single cent split between two tenants, then a restart.
    $result = Invoke-BoardMate @('5', '2024-03', '0', '0', '0', '0', '0', '1', '0.01', '0', '1', '0')
    Assert-Contains $result 'Bill posted.'
    $result = Invoke-BoardMate @('5', '2024-03', '0')
    Assert-Contains $result 'Second  102  31  0  0.00  0.01  0.01'
    Assert-Contains $result 'Third  102  31  0  0.00  0.00  0.00'

    # Only the unmetered room is occupied in January. A cancelled preview is reusable.
    $result = Invoke-BoardMate @(
        '3', '101', 'January', '2024-01-01', '2024-01-31'
        '5', '2024-01', '0', '1', '1.5555', '0', '0', '0', '0', '0', '0'
        '5', '2024-01', '0', '1', '1.5555', '0', '0', '0', '0', '0', '1'
        '9', '0'
    )
    Assert-Contains $result 'Bill cancelled.'
    Assert-Contains $result 'January  101  31  0  1.56  0.00  1.56'
    Assert-Contains $result 'Based on: 2024-12 2024-03 2024-02'
    Assert-Contains $result 'Estimated total: 413.34'
    Write-Output 'BoardMate tests passed.'
}
finally {
    Pop-Location
    if ((Split-Path -Parent $work) -eq $PSScriptRoot -and (Split-Path -Leaf $work) -like '.boardmate-test-*') {
        Remove-Item -LiteralPath $work -Recurse -Force
    }
}
