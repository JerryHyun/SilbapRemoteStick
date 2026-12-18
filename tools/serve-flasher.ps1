# Windows without Python or Node: serves the flasher folder on http://localhost:8765/ (Ctrl+C to stop).
#   powershell -ExecutionPolicy Bypass -File tools\serve-flasher.ps1
$root = (Resolve-Path (Join-Path $PSScriptRoot "..\flasher")).Path
$l = New-Object System.Net.HttpListener
$l.Prefixes.Add("http://localhost:8765/")
$l.Start()
Write-Host "HoopLoop Stick installer: http://localhost:8765/  (Ctrl+C to stop)"
$types = @{ ".html"="text/html; charset=utf-8"; ".js"="text/javascript"; ".json"="application/json"; ".txt"="text/plain; charset=utf-8" }
while ($l.IsListening) {
  $c = $l.GetContext()
  $rel = [Uri]::UnescapeDataString($c.Request.Url.AbsolutePath).TrimStart("/")
  if ($rel -eq "" -or $rel.EndsWith("/")) { $rel += "index.html" }
  $f = [IO.Path]::GetFullPath((Join-Path $root $rel))
  if ($f.StartsWith($root) -and (Test-Path $f -PathType Leaf)) {
    $b = [IO.File]::ReadAllBytes($f)
    $t = $types[[IO.Path]::GetExtension($f)]; if (-not $t) { $t = "application/octet-stream" }
    $c.Response.ContentType = $t
    $c.Response.OutputStream.Write($b, 0, $b.Length)
  } else { $c.Response.StatusCode = 404 }
  $c.Response.Close()
}
