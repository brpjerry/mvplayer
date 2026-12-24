# The player in Windows' media controls (src/ui/SystemMediaControls.cpp), as
# Windows itself lists it: ci/smoke.sh runs this on Windows with an album of
# two songs, a cover that is put beside them while it plays, and a video of the
# first that is longer than the song. Listed only while something is loaded,
# with title, artist, cover, state, length and position; its buttons, the seek
# bar and the media keys work the player, the keys with another window in front
# and with the player's window hidden. Windows PowerShell, whose .NET can call
# WinRT. (The same on Linux: media-controls-check.py.)
# Usage: media-controls-check.ps1 <mvplayer.exe> <work folder>
# (<work folder>\lib-media: the album "Probes" by Ann, "One" (90 s) and "Two"
# (80 s), without a cover; mvlib-media: the video of "One" (120 s);
# media-cover.jpg: the album's cover, for later)
param([string]$Exe, [string]$Work)
$ErrorActionPreference = 'Stop'

Add-Type -AssemblyName System.Runtime.WindowsRuntime, System.Drawing
$managerType = [Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager, Windows.Media.Control, ContentType = WindowsRuntime]
$propsType = [Windows.Media.Control.GlobalSystemMediaTransportControlsSessionMediaProperties, Windows.Media.Control, ContentType = WindowsRuntime]
$streamType = [Windows.Storage.Streams.IRandomAccessStreamWithContentType, Windows.Storage.Streams, ContentType = WindowsRuntime]
$asTask = [System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object {
    $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1' } | Select-Object -First 1
$asStream = [System.IO.WindowsRuntimeStreamExtensions].GetMethods() | Where-Object { $_.Name -eq 'AsStreamForRead' -and $_.GetParameters().Count -eq 1 } | Select-Object -First 1
function Await($operation, $type) {
    $task = $asTask.MakeGenericMethod($type).Invoke($null, @($operation))
    if (-not $task.Wait(15000)) { throw 'Windows does not answer' }
    $task.Result
}
Add-Type @'
using System;
using System.Runtime.InteropServices;
public static class Desktop {
    [DllImport("user32.dll")] static extern void keybd_event(byte key, byte scan, uint flags, UIntPtr extra);
    [DllImport("user32.dll")] static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] static extern uint GetWindowThreadProcessId(IntPtr window, out uint process);
    public static void Press(byte key) { keybd_event(key, 0, 1, UIntPtr.Zero); keybd_event(key, 0, 3, UIntPtr.Zero); }
    public static uint InFront() { uint p = 0; GetWindowThreadProcessId(GetForegroundWindow(), out p); return p; }
}
'@

$failed = 0
function Check($what, $ok, $found) {
    if ($ok) { Write-Output "  $what ($found)" } else { Write-Output "FAIL: $what ($found)"; $script:failed++ }
}
function Within($seconds, $condition) {
    $end = (Get-Date).AddSeconds($seconds)
    while (-not (& $condition) -and (Get-Date) -lt $end) { Start-Sleep -Milliseconds 200 }
}

$name = "mvplayer-media-$PID"
$app = Start-Process $Exe -PassThru -RedirectStandardError "$Work\media.log" -ArgumentList @(
    '--config', "`"$Work\media.conf`"", '--music-dir', "`"$Work\lib-media`"", '--mv-dir', "`"$Work\mvlib-media`"", '--ipc', $name, '--mute')
$null = $app.Handle # (kept, for the exit code)
$other = $null
try {
    $pipe = New-Object System.IO.Pipes.NamedPipeClientStream '.', $name, 'InOut'
    $pipe.Connect(60000)
    $reader = New-Object System.IO.StreamReader $pipe
    $writer = New-Object System.IO.StreamWriter $pipe
    $writer.AutoFlush = $true
    function Say($line) {
        $writer.Write("$line`n")
        $answer = $reader.ReadLineAsync()
        if (-not $answer.Wait(30000)) { throw "the player does not answer: $line" }
        $answer.Result
    }
    function State { Say 'state' | ConvertFrom-Json }

    $manager = Await ($managerType::RequestAsync()) $managerType
    function Session { $manager.GetSessions() | Where-Object { $_.SourceAppUserModelId -match 'mvplayer' } | Select-Object -First 1 }
    function Shown { $s = Session; if ($s) { Await ($s.TryGetMediaPropertiesAsync()) $propsType } }
    function Status { $s = Session; if ($s) { "$($s.GetPlaybackInfo().PlaybackStatus)" } }

    Within 60 { $s = State; $s.libraryTracks -eq 2 -and -not $s.scanning }
    # (Another player's, on a desktop in use, is not to be pressed.)
    if (Session) { throw 'a player is listed already: this one, idle, or another' }
    Check 'idle, it is not listed' $true "listed: $(($manager.GetSessions() | ForEach-Object SourceAppUserModelId) -join ', ')"

    $null = Say 'mode music'
    Within 15 { (State).albumsShown -eq 1 }
    $null = Say 'play-album 0'
    Within 15 { (State).playingNow -and (Shown).Title -eq 'One' }
    $shown = Shown
    Check 'playing, it is listed' (Session) (Session).SourceAppUserModelId
    Check 'title and artist' ($shown.Title -eq 'One' -and $shown.Artist -eq 'Ann' -and $shown.AlbumArtist -eq 'Ann') "$($shown.Title), $($shown.Artist), $($shown.AlbumArtist)"
    Check 'no cover yet' (-not $shown.Thumbnail) "a cover: $([bool]$shown.Thumbnail)"
    $loads = (State).loads
    Start-Sleep -Milliseconds 1100 # (the folder has to be newer than the note that it has no picture: CoverCache)
    Copy-Item "$Work\media-cover.jpg" "$Work\lib-media\P\cover.jpg"
    $null = Say 'rescan'
    Within 15 { (Shown).Thumbnail }
    $shown = Shown
    $color = 'no cover'
    if ($shown.Thumbnail) {
        $picture = $asStream.Invoke($null, @((Await ($shown.Thumbnail.OpenReadAsync()) $streamType)))
        $color = (New-Object System.Drawing.Bitmap $picture).GetPixel(50, 50)
    }
    Check 'the cover (orange), once it is made' ($color.R -gt 200 -and $color.B -lt 80) $color
    Check 'and the song played on' ((State).loads -eq $loads -and (State).playing -eq 'One') "$((State).playing), loaded $((State).loads - $loads) times since"
    $can = (Session).GetPlaybackInfo().Controls
    Check 'its buttons' ($can.IsPauseEnabled -and $can.IsNextEnabled -and $can.IsPreviousEnabled -and $can.IsPlaybackPositionEnabled) "pause $($can.IsPauseEnabled), next $($can.IsNextEnabled), previous $($can.IsPreviousEnabled), seek $($can.IsPlaybackPositionEnabled)"
    $line = (Session).GetTimelineProperties()
    Check 'its length' ([math]::Abs($line.EndTime.TotalSeconds - 90) -lt 1) $line.EndTime

    $null = Await ((Session).TryPauseAsync()) ([bool])
    Within 5 { (Status) -eq 'Paused' }
    Check 'pause' (-not (State).playingNow -and (Status) -eq 'Paused') (Status)
    # (Paused and silent, the player says it is up to 0.2 s before where it was
    # sent: that much is in the output's buffer.)
    $from = (State).position
    $null = Await ((Session).TryChangePlaybackPositionAsync([long](($from + 0.9) * 10000000))) ([bool])
    $moved = { $at = (State).position; $at -gt $from + 0.5 -and $at -lt $from + 1 -and [math]::Abs((Session).GetTimelineProperties().Position.TotalSeconds - $at) -lt 0.01 }
    Within 5 $moved
    Check 'a short seek while paused' ((& $moved) -and -not (State).playingNow -and (Status) -eq 'Paused') "from $from s to $((State).position) s, shown $((Session).GetTimelineProperties().Position), $(Status)"
    $null = Await ((Session).TryPlayAsync()) ([bool])
    Within 5 { (Status) -eq 'Playing' }
    Check 'play' ((State).playingNow -and (Status) -eq 'Playing') (Status)
    $null = Await ((Session).TryChangePlaybackPositionAsync(50 * 10000000)) ([bool])
    $there = { foreach ($at in (State).position, (Session).GetTimelineProperties().Position.TotalSeconds) { if ($at -lt 49 -or $at -gt 60) { return $false } }; $true }
    Within 5 $there
    Check 'seek to 50 s' (& $there) "at $((State).position) s, shown $((Session).GetTimelineProperties().Position)"
    $null = Await ((Session).TrySkipNextAsync()) ([bool])
    Within 5 { (Shown).Title -eq 'Two' }
    Check 'next' ((State).playing -eq 'Two' -and (Shown).Title -eq 'Two') "$((State).playing), shown $((Shown).Title)"
    $null = Await ((Session).TrySkipPreviousAsync()) ([bool])
    Within 5 { (Shown).Title -eq 'One' }
    Check 'previous' ((State).playing -eq 'One' -and (Shown).Title -eq 'One') "$((State).playing), shown $((Shown).Title)"

    # The song's video in its place, half a minute longer than the song.
    $null = Say 'video-follows on'
    $null = Say 'play-album 0'
    Within 15 { $s = State; $s.videoUp -and [math]::Abs($s.duration - 120) -lt 1 -and [math]::Abs((Session).GetTimelineProperties().EndTime.TotalSeconds - $s.duration) -lt 0.01 }
    $s = State
    $line = (Session).GetTimelineProperties()
    Check "the video's length" ($s.videoUp -and [math]::Abs($line.EndTime.TotalSeconds - $s.duration) -lt 0.01 -and $line.MaxSeekTime -eq $line.EndTime) "$($line.EndTime), the player's $($s.duration) s"
    $null = Await ((Session).TryChangePlaybackPositionAsync(100 * 10000000)) ([bool])
    $there = { foreach ($at in (State).position, (Session).GetTimelineProperties().Position.TotalSeconds) { if ($at -lt 99 -or $at -gt 110) { return $false } }; $true }
    Within 5 $there
    Check "a seek past the song's length" ((& $there) -and (State).playing -eq 'One') "at $((State).position) s, shown $((Session).GetTimelineProperties().Position)"
    $null = Say 'video-follows off'
    $null = Say 'play-album 0'
    Within 15 { $s = State; -not $s.videoUp -and [math]::Abs($s.duration - 90) -lt 1 -and [math]::Abs((Session).GetTimelineProperties().EndTime.TotalSeconds - $s.duration) -lt 0.01 }
    Check "and the song's own again" ([math]::Abs((Session).GetTimelineProperties().EndTime.TotalSeconds - 90) -lt 1) (Session).GetTimelineProperties().EndTime

    $other = Start-Process notepad -PassThru
    Within 15 { [Desktop]::InFront() -notin 0, $app.Id }
    if ((Await ($managerType::RequestAsync()) $managerType).GetCurrentSession().SourceAppUserModelId -notmatch 'mvplayer') { throw 'the media keys are for another player here' }
    foreach ($hidden in $false, $true) {
        if ($hidden) {
            $null = Say 'hide'
            Within 5 { (State).windowVisible -eq $false }
            Check 'its window is hidden' ((State).windowVisible -eq $false) "visible: $((State).windowVisible)"
            $where = 'with the window hidden'
        } else {
            $front = [Desktop]::InFront()
            Check 'another window is in front' ($front -notin 0, $app.Id) (Get-Process -Id $front).ProcessName
            $where = 'with another window in front'
        }
        Within 5 { (State).playingNow }
        [Desktop]::Press(0xB3)
        Within 5 { -not (State).playingNow }
        Check "the play/pause key, $where" (-not (State).playingNow) (Status)
        [Desktop]::Press(0xB3)
        Within 5 { (State).playingNow }
        Check 'and once more' (State).playingNow (Status)
        [Desktop]::Press(0xB0)
        Within 5 { (State).playing -eq 'Two' }
        Check 'the next key' ((State).playing -eq 'Two') (State).playing
        [Desktop]::Press(0xB1)
        Within 5 { (State).playing -eq 'One' }
        Check 'the previous key' ((State).playing -eq 'One') (State).playing
    }

    $null = Await ((Session).TryStopAsync()) ([bool])
    Within 10 { -not (Session) }
    Check 'stop, and it is not listed' (-not (Session) -and -not (State).playing) (Status)
    $null = Say 'play-album 0'
    Within 10 { Session }
    Check 'playing again, it is' (Session) (Status)
    $null = Say 'quit'
    Check 'it quits' ($app.WaitForExit(20000) -and $app.ExitCode -eq 0) "exit code $($app.ExitCode)"
    Within 10 { -not (Session) }
    Check 'and is not listed anymore' (-not (Session)) (Status)
} finally {
    if ($other -and -not $other.HasExited) { $other.Kill() }
    if (-not $app.HasExited) { $app.Kill() }
    if ($failed -or $Error.Count) { Get-Content "$Work\media.log" -Tail 40 }
}
exit $failed
