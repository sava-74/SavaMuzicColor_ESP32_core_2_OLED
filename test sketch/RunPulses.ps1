param([string]$Port = 'COM8', [switch]$Bands, [switch]$Mix, [switch]$Bass)
$ErrorActionPreference = 'Stop'
if (([int]$Bands.IsPresent + [int]$Mix.IsPresent + [int]$Bass.IsPresent) -gt 1) { throw 'Select only one test' }
$name = if ($Bass) { 'bass' } elseif ($Mix) { 'mix' } elseif ($Bands) { 'bands' } else { 'pulses' }
$script = Join-Path $PSScriptRoot "$name.py"
python -X utf8 $script
if ($LASTEXITCODE) { throw 'WAV generation failed' }
$folder = Join-Path $PSScriptRoot 'logs'
$player = [System.Media.SoundPlayer]::new((Join-Path $folder "$name.wav"))
$player.Load()
$device = [System.IO.Ports.SerialPort]::new($Port, 115200)
$device.ReadTimeout = 3000
$device.ReadBufferSize = 65536
$prefix = if ($name -eq 'pulses') { 'pulse' } else { $name }
$path = Join-Path $folder ("${prefix}_{0:yyyyMMdd_HHmmss_fff}.log" -f (Get-Date))
try {
    $device.Open()
    # До воспроизведения проверяем режим скетча и шаг DMA.
    $clock = [Diagnostics.Stopwatch]::StartNew()
    do {
        $line = $device.ReadLine().Trim()
        if ($clock.Elapsed.TotalSeconds -gt 6) { throw 'Expected PULSE_TEST=1 and hop=128' }
    } until ($line -match '^P[0-9A-F]{8} 128 [0-9A-F]{16}$' -or
             $line -match '^D[0-9A-F]{8} 128 [0-9A-F]{26}$')
    $out = [IO.StreamWriter]::new($path, $false, [Text.Encoding]::ASCII)
    $clock.Restart()
    $player.Play()
    while ($clock.Elapsed.TotalSeconds -lt 38) {
        $frame = $device.ReadLine()
        # Прежним тестам передаём только исходные восемь полос.
        if (!$Bass -and $frame -match '^D([0-9A-F]{8} 128 [0-9A-F]{16})[0-9A-F]{10}$') {
            $frame = 'P' + $Matches[1]
        }
        $out.WriteLine($frame)
    }
} finally {
    $player.Stop()
    $player.Dispose()
    $device.Dispose()
    if ($out) { $out.Dispose() }
}
Write-Output $path
python -X utf8 $script $path
if ($LASTEXITCODE) { throw 'Analysis failed' }
