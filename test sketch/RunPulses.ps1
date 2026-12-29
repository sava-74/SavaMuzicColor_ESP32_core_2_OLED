param([string]$Port = 'COM8')
$ErrorActionPreference = 'Stop'
$script = Join-Path $PSScriptRoot 'pulses.py'
python -X utf8 $script
if ($LASTEXITCODE) { throw 'WAV generation failed' }
$folder = Join-Path $PSScriptRoot 'logs'
$player = [System.Media.SoundPlayer]::new((Join-Path $folder 'pulses.wav'))
$player.Load()
$device = [System.IO.Ports.SerialPort]::new($Port, 115200)
$device.ReadTimeout = 3000
$device.ReadBufferSize = 65536
$path = Join-Path $folder ("pulse_{0:yyyyMMdd_HHmmss_fff}.log" -f (Get-Date))
try {
    $device.Open()
    # До воспроизведения проверяем режим скетча и шаг DMA.
    $clock = [Diagnostics.Stopwatch]::StartNew()
    do {
        $line = $device.ReadLine().Trim()
        if ($clock.Elapsed.TotalSeconds -gt 6) { throw 'Expected PULSE_TEST=1 and hop=128' }
    } until ($line -match '^P[0-9A-F]{8} 128 [0-9A-F]{16}$')
    $out = [IO.StreamWriter]::new($path, $false, [Text.Encoding]::ASCII)
    $clock.Restart()
    $player.Play()
    while ($clock.Elapsed.TotalSeconds -lt 38) {
        $out.WriteLine($device.ReadLine())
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
