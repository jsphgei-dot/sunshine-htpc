# The PC's own WiFi network for Moonlight clients through Windows' Mobile hotspot, with the owner's own name, password
# and state put back on stop. Sunshine runs it as its hotspot_command, and hotspot/README.md lists its commands
param(
    [Parameter(Mandatory = $true, Position = 0)][ValidateSet('start', 'stop')][string]$Command,
    [Parameter(Position = 1)][string]$File
)
$ErrorActionPreference = 'Stop'
if (-not $File) { $File = $env:SUNSHINE_HOTSPOT_FILE }
if (-not $File) { $File = Join-Path $env:APPDATA 'Sunshine\hotspot.json' }
$Before = "$File.before"

Add-Type -AssemblyName System.Runtime.WindowsRuntime
$methods = [System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object { $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 }
$asTaskResult = $methods | Where-Object { $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1' } | Select-Object -First 1
$asTaskAction = $methods | Where-Object { $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncAction' } | Select-Object -First 1
$resultType = [Windows.Networking.NetworkOperators.NetworkOperatorTetheringOperationResult, Windows.Networking.NetworkOperators, ContentType = WindowsRuntime]
$null = [Windows.Networking.NetworkOperators.NetworkOperatorTetheringManager, Windows.Networking.NetworkOperators, ContentType = WindowsRuntime]

function Await($operation) {
    $task = $asTaskResult.MakeGenericMethod($resultType).Invoke($null, @($operation))
    $null = $task.Wait(-1)
    $task.Result
}

function AwaitAction($operation) {
    $task = $asTaskAction.Invoke($null, @($operation))
    $null = $task.Wait(-1)
}

# The name and password, made once and kept, so a client can be told them before the network is up
function Get-Details {
    if (Test-Path -LiteralPath $File) {
        try {
            $saved = Get-Content -LiteralPath $File -Raw | ConvertFrom-Json
            if ($saved.ssid -match '^[ -~]{1,32}$' -and $saved.password -match '^[ -~]{8,63}$') { return $saved }
        } catch { }
    }
    $hostName = ($env:COMPUTERNAME -replace '[^0-9A-Za-z]', '')
    if (-not $hostName) { $hostName = 'PC' }
    $ssid = "Sunshine $hostName"
    if ($ssid.Length -gt 32) { $ssid = $ssid.Substring(0, 32) }
    $bytes = New-Object byte[] 12
    [System.Security.Cryptography.RandomNumberGenerator]::Create().GetBytes($bytes)
    $password = [Convert]::ToBase64String($bytes).Replace('+', '-').Replace('/', '_')
    $saved = [pscustomobject]@{ ssid = $ssid; password = $password; address = '192.168.137.1' }
    $null = New-Item -ItemType Directory -Force -Path (Split-Path -Parent $File)
    $saved | ConvertTo-Json -Compress | Set-Content -LiteralPath $File -Encoding UTF8
    $saved
}

function Set-AccessPoint($manager, $ssid, $password) {
    $config = $manager.GetCurrentAccessPointConfiguration()
    $config.Ssid = $ssid
    $config.Passphrase = $password
    AwaitAction ($manager.ConfigureAccessPointAsync($config))
}

$connection = [Windows.Networking.Connectivity.NetworkInformation, Windows.Networking.Connectivity, ContentType = WindowsRuntime]::GetInternetConnectionProfile()
if ($null -eq $connection) { throw 'this PC has no network connection for the Mobile hotspot to share' }
$manager = [Windows.Networking.NetworkOperators.NetworkOperatorTetheringManager]::CreateFromConnectionProfile($connection)
$current = $manager.GetCurrentAccessPointConfiguration()
$on = $manager.TetheringOperationalState -eq 'On'

if ($Command -eq 'start') {
    $details = Get-Details
    if ($current.Ssid -ne $details.ssid -or $current.Passphrase -ne $details.password) {
        # The owner's own settings are kept once, so a second start doesn't save these as theirs
        if (-not (Test-Path -LiteralPath $Before)) {
            [pscustomobject]@{ on = $on; ssid = $current.Ssid; password = $current.Passphrase } | ConvertTo-Json -Compress | Set-Content -LiteralPath $Before -Encoding UTF8
        }
        if ($on) { $null = Await ($manager.StopTetheringAsync()) }
        Set-AccessPoint $manager $details.ssid $details.password
    }
    if ($manager.TetheringOperationalState -ne 'On') {
        $result = Await ($manager.StartTetheringAsync())
        if ("$($result.Status)" -ne 'Success') { throw "the Mobile hotspot didn't start: $($result.Status) $($result.AdditionalErrorMessage)" }
    }
} else {
    if ($on) { $null = Await ($manager.StopTetheringAsync()) }
    if (Test-Path -LiteralPath $Before) {
        $saved = Get-Content -LiteralPath $Before -Raw | ConvertFrom-Json
        if ($saved.ssid) { Set-AccessPoint $manager $saved.ssid $saved.password }
        if ($saved.on) { $null = Await ($manager.StartTetheringAsync()) }
        Remove-Item -LiteralPath $Before
    }
}
