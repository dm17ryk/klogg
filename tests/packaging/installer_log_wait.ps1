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

# The part of $text from character $fromOffset on, or '' when $text is shorter than that. The log
# is read while the supervisor writes it, so an earlier read can be longer than a later one (for
# example when a read catches a multi-byte character half written, #348): never index a read with another read's length.
function Get-LogTextSince([string]$text, [int]$fromOffset) {
    return $text.Substring([Math]::Min([Math]::Max($fromOffset, 0), $text.Length))
}

# Watches the log from character $fromOffset on. $deadlineSeconds bounds only the wait for the first
# server start: once one has shown, the watch always lasts until at least $minimumSeconds have
# passed both since it began and since that first start, so a start that fails soon after a late
# first start is still seen. The counts come from the last read of the log, made at the moment the
# watch ends. Returns the whole text, the part after $fromOffset and the counts of ' started ' and
# ' start-failed ' lines in that part.
function Wait-SupervisorStarts([string]$path, [int]$fromOffset, [double]$minimumSeconds = 3,
        [double]$deadlineSeconds = 60) {
    $began = Get-Date
    $firstStart = $null
    while ($true) {
        $text = Read-LogText $path
        $after = Get-LogTextSince $text $fromOffset
        $starts = ([regex]::Matches($after, '(?m) started ')).Count
        $failed = ([regex]::Matches($after, '(?m) start-failed ')).Count
        $now = Get-Date
        if ($starts -gt 0 -and $null -eq $firstStart) { $firstStart = $now }
        $watched = ($now - $began).TotalSeconds
        $done = if ($null -eq $firstStart) {
            $watched -ge $deadlineSeconds
        } else {
            $watched -ge $minimumSeconds -and ($now - $firstStart).TotalSeconds -ge $minimumSeconds
        }
        if ($done) {
            return [pscustomobject]@{ Text = $text; After = $after; Started = $starts; Failed = $failed }
        }
        Start-Sleep -Milliseconds 250
    }
}
