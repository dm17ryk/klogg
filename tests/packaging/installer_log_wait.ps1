# Helpers of windows_installer_test.ps1 for reading the MCP server supervisor's log (#301).
# Dot-sourced by that script; tested by test_installer_log_wait.py. They work under
# Set-StrictMode -Version Latest and in Windows PowerShell 5.1.

# The log's text: '' while the file does not exist or is still empty (Get-Content -Raw returns
# $null for an empty file, and .Length on $null throws under strict mode).
function Read-LogText([string]$path) {
    if (!(Test-Path -LiteralPath $path)) { return '' }
    $text = Get-Content -LiteralPath $path -Raw
    if ($null -eq $text) { return '' }
    return [string]$text
}

# Watches the log from character $fromOffset on. It returns once a server start has shown and at
# least $minimumSeconds have passed both since the watch began and since that first start, so a
# start that fails soon after a late first start is still seen; or at $deadlineSeconds. Returns the
# whole text, the part after $fromOffset and the counts of ' started ' and ' start-failed ' lines
# in that part.
function Wait-SupervisorStarts([string]$path, [int]$fromOffset, [double]$minimumSeconds = 3,
        [double]$deadlineSeconds = 60) {
    $began = Get-Date
    $firstStart = $null
    while ($true) {
        $text = Read-LogText $path
        $after = $text.Substring([Math]::Min($fromOffset, $text.Length))
        $starts = ([regex]::Matches($after, '(?m) started ')).Count
        $failed = ([regex]::Matches($after, '(?m) start-failed ')).Count
        $now = Get-Date
        if ($starts -gt 0 -and $null -eq $firstStart) { $firstStart = $now }
        $watched = ($now - $began).TotalSeconds
        $sinceFirst = if ($null -eq $firstStart) { 0 } else { ($now - $firstStart).TotalSeconds }
        if (($starts -gt 0 -and $watched -ge $minimumSeconds -and $sinceFirst -ge $minimumSeconds) -or
                $watched -ge $deadlineSeconds) {
            return [pscustomobject]@{ Text = $text; After = $after; Started = $starts; Failed = $failed }
        }
        Start-Sleep -Milliseconds 250
    }
}
