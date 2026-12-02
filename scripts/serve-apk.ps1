# Serves the built APK over the LAN so a phone can install it from a browser.
# Raw TcpListener, not HttpListener: no URL ACL needed.
#
# Windows Firewall blocks inbound on a "Public" Wi-Fi profile, which is what most
# home networks get categorised as. Adding the rule needs admin, so this script
# relaunches itself elevated once (one UAC prompt) and adds a scoped rule.
#
# Usage:  powershell -ExecutionPolicy Bypass -File scripts\serve-apk.ps1 [-Port 8080]
param(
    [int]$Port = 8080,
    [string]$Root = "",
    [switch]$NoFirewall,
    [switch]$Elevated
)

$ErrorActionPreference = "Stop"

function Test-Admin {
    $id = [Security.Principal.WindowsIdentity]::GetCurrent()
    (New-Object Security.Principal.WindowsPrincipal $id).IsInRole(
        [Security.Principal.WindowsBuiltInRole]::Administrator)
}

$ruleName = "OpenWire LAN APK $Port"

# ---------------------------------------------------------------- firewall

if (-not $NoFirewall) {
    $existing = Get-NetFirewallRule -Direction Inbound -ErrorAction SilentlyContinue |
                Where-Object { $_.DisplayName -eq $ruleName -and $_.Enabled -eq 'True' }

    if (-not $existing) {
        if (-not (Test-Admin)) {
            Write-Host ""
            Write-Host "  Firewall has no inbound rule for TCP $Port, and this shell is not elevated."
            Write-Host "  Relaunching with one UAC prompt so the phone can actually reach this port..."
            Write-Host ""
            $self = $MyInvocation.MyCommand.Path
            $argList = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", "`"$self`"",
                         "-Port", "$Port", "-Elevated")
            if ($Root) { $argList += @("-Root", "`"$Root`"") }
            try {
                Start-Process powershell -Verb RunAs -ArgumentList $argList | Out-Null
            } catch {
                Write-Host "  UAC was declined. The phone will not be able to connect."
                Write-Host "  Options: re-run and accept the prompt, or use USB/adb instead."
                Read-Host "  press enter to exit"
            }
            exit
        }

        try {
            New-NetFirewallRule -DisplayName $ruleName -Direction Inbound -Action Allow `
                -Protocol TCP -LocalPort $Port -Profile Any -ErrorAction Stop | Out-Null
            Write-Host "  firewall: opened inbound TCP $Port (all profiles)"
        } catch {
            Write-Host "  firewall: could not add rule - $($_.Exception.Message)"
        }
    } else {
        Write-Host "  firewall: rule already present for TCP $Port"
    }
}

# ---------------------------------------------------------------- target file

if ([string]::IsNullOrEmpty($Root)) {
    $Root = Join-Path (Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)) "dist"
}
$Root = (Resolve-Path $Root).Path

$apk = Get-ChildItem $Root -Filter *.apk | Select-Object -First 1
if (-not $apk) { throw "no .apk in $Root - build it first" }

$mime = @{
    ".apk" = "application/vnd.android.package-archive"
    ".exe" = "application/octet-stream"
    ".txt" = "text/plain; charset=utf-8"
    ".png" = "image/png"
}

# ---------------------------------------------------------------- listener

$listener = [System.Net.Sockets.TcpListener]::new([System.Net.IPAddress]::Any, $Port)
try {
    $listener.Start()
} catch {
    throw "port $Port is taken - pass -Port 8081"
}

function Get-Rank([string]$ip) {
    if ($ip -like "192.168.*") { return 0 }
    if ($ip -like "10.*") { return 1 }
    if ($ip -match "^172\.(1[6-9]|2[0-9]|3[01])\.") { return 2 }
    return 9
}

$found = @()
foreach ($ip in [System.Net.Dns]::GetHostAddresses([System.Net.Dns]::GetHostName())) {
    if ($ip.AddressFamily -ne [System.Net.Sockets.AddressFamily]::InterNetwork) { continue }
    $s = $ip.ToString()
    if ($s -like "127.*" -or $s -like "169.254.*") { continue }
    $found += $s
}
$found = $found | Sort-Object -Property @{ Expression = { Get-Rank $_ } }

$primary = if ($found.Count -gt 0) { $found[0] } else { "127.0.0.1" }

# ---------------------------------------------------------------- self-check

$probe = $null
try {
    $req = [System.Net.HttpWebRequest]::Create("http://$($primary):$Port/")
    $req.Timeout = 3000
    $req.Method = "HEAD"
    $resp = $req.GetResponse()
    $probe = $resp.StatusCode.value__
    $resp.Close()
} catch {
    $probe = "failed: " + $_.Exception.Message.Split("`n")[0]
}

Write-Host ""
Write-Host "  serving  $Root"
Write-Host ("  file     {0}  ({1:N0} bytes)" -f $apk.Name, $apk.Length)
Write-Host ("  bound    0.0.0.0:{0}   self-test on {1}: {2}" -f $Port, $primary, $probe)
Write-Host ""
Write-Host "  TYPE THIS EXACTLY, PORT INCLUDED:" -ForegroundColor Yellow
Write-Host ""
Write-Host "      http://$($primary):$Port/" -ForegroundColor Green
Write-Host ""
if ($found.Count -gt 1) {
    Write-Host "  other addresses on this box (wrong one = no response):"
    foreach ($s in $found[1..($found.Count - 1)]) { Write-Host "      http://$($s):$Port/" -ForegroundColor DarkGray }
    Write-Host ""
}
Write-Host "  phone must be on the SAME wifi. then: tap the file, allow installs."
Write-Host "  ctrl-c here to stop serving."
Write-Host ""

# ---------------------------------------------------------------- serve

function Send-Bytes($stream, [string]$status, [string]$type, [byte[]]$body) {
    $head = "HTTP/1.1 $status`r`nContent-Type: $type`r`nContent-Length: $($body.Length)`r`n" +
            "Connection: close`r`nCache-Control: no-store`r`n`r`n"
    $hb = [Text.Encoding]::ASCII.GetBytes($head)
    $stream.Write($hb, 0, $hb.Length)
    if ($body.Length -gt 0) { $stream.Write($body, 0, $body.Length) }
    $stream.Flush()
}

while ($true) {
    $client = $listener.AcceptTcpClient()
    $remote = ""
    try {
        $remote = $client.Client.RemoteEndPoint.ToString()
        $client.ReceiveTimeout = 5000
        $stream = $client.GetStream()

        $buffer = New-Object byte[] 4096
        $sb = New-Object Text.StringBuilder
        do {
            $n = $stream.Read($buffer, 0, $buffer.Length)
            if ($n -le 0) { break }
            [void]$sb.Append([Text.Encoding]::ASCII.GetString($buffer, 0, $n))
        } while ($sb.ToString() -notmatch "`r`n`r`n" -and $sb.Length -lt 8192)

        $first = ($sb.ToString() -split "`r`n")[0]
        $parts = $first -split " "
        $method = if ($parts.Count -ge 1) { $parts[0].ToUpper() } else { "GET" }
        $path = if ($parts.Count -ge 2) { $parts[1] } else { "/" }
        $path = $path.Split("?")[0]
        $name = [Uri]::UnescapeDataString($path.TrimStart("/"))

        if ([string]::IsNullOrEmpty($name)) {
            $links = (Get-ChildItem $Root -File | ForEach-Object {
                "<a class='f' href='/$([Uri]::EscapeDataString($_.Name))'>$($_.Name)<span>$('{0:N0}' -f $_.Length) bytes</span></a>"
            }) -join ""
            $html = "<!doctype html><meta name=viewport content='width=device-width,initial-scale=1'>" +
                    "<title>OpenWire</title><style>" +
                    "body{background:#0B0D10;color:#E8EDF2;font:16px/1.5 system-ui,sans-serif;margin:0;padding:28px}" +
                    "h1{font-size:26px;margin:0 0 4px}p{color:#8A94A6;margin:0 0 26px;font-size:14px}" +
                    "a.f{display:block;background:#12161C;border:1px solid #1F262F;border-radius:14px;" +
                    "padding:16px 18px;margin-bottom:10px;color:#6EE7B7;text-decoration:none;font-weight:600}" +
                    "a.f span{display:block;color:#8A94A6;font-weight:400;font-size:13px;margin-top:2px}" +
                    "</style><h1>OpenWire</h1><p>tap to download, then allow installs from this browser</p>$links"
            Send-Bytes $stream "200 OK" "text/html; charset=utf-8" ([Text.Encoding]::UTF8.GetBytes($html))
            Write-Host "  $remote  index"
            continue
        }

        $target = Join-Path $Root $name
        $full = [IO.Path]::GetFullPath($target)

        if (-not $full.StartsWith($Root, [StringComparison]::OrdinalIgnoreCase)) {
            Send-Bytes $stream "403 Forbidden" "text/plain" ([Text.Encoding]::UTF8.GetBytes("no"))
            Write-Host "  $remote  403 $name"
            continue
        }

        if (-not (Test-Path $full -PathType Leaf)) {
            Send-Bytes $stream "404 Not Found" "text/plain" ([Text.Encoding]::UTF8.GetBytes("not found"))
            Write-Host "  $remote  404 $name"
            continue
        }

        $ext = [IO.Path]::GetExtension($full).ToLower()
        $type = if ($mime.ContainsKey($ext)) { $mime[$ext] } else { "application/octet-stream" }
        $bytes = [IO.File]::ReadAllBytes($full)

        if ($method -eq "HEAD") {
            $head = "HTTP/1.1 200 OK`r`nContent-Type: $type`r`nContent-Length: $($bytes.Length)`r`nConnection: close`r`n`r`n"
            $hb = [Text.Encoding]::ASCII.GetBytes($head)
            $stream.Write($hb, 0, $hb.Length)
            $stream.Flush()
            continue
        }

        Send-Bytes $stream "200 OK" $type $bytes
        Write-Host ("  {0}  sent {1} ({2:N0} bytes)" -f $remote, $name, $bytes.Length)
    } catch {
        Write-Host "  $remote  failed: $($_.Exception.Message.Split("`n")[0])"
    } finally {
        $client.Close()
    }
}
