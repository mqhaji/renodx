# Lists or extracts entries of the game's QAR archives (read-only, shared open) with GzsTool.Core. Set GZSTOOL_DIR to the folder that holds its DLLs and qar_dictionary.txt.
# -Archive <dat path> -Match <regex on the entry path> [-Out <dir>] ; with -Out, matching entries are written,
# and .fpk/.fpkd entries are also unpacked into <dir>/<entry path>_fpk(d)/ .
# -Find <regex>: instead of listing, read each matching entry in memory and print the ones whose bytes (as Latin-1 text) match.
param([string]$Archive, [string]$Match = '.', [string]$Out = '', [switch]$Unpack, [string]$Find = '')
$ErrorActionPreference = "Stop"
$d = $env:GZSTOOL_DIR
[void][Reflection.Assembly]::LoadFrom("$d\CityHash.dll")
[void][Reflection.Assembly]::LoadFrom("$d\Zlib.Portable.dll")
$asm = [Reflection.Assembly]::LoadFrom("$d\GzsTool.Core.dll")
$hashing = $asm.GetType('GzsTool.Core.Utility.Hashing')
$flags = [Reflection.BindingFlags]'Public,NonPublic,Static,Instance'
[void]$hashing.GetMethod('ReadDictionary', $flags).Invoke($null, @("$d\qar_dictionary.txt"))
$fs = New-Object IO.FileStream($Archive, [IO.FileMode]::Open, [IO.FileAccess]::Read, [IO.FileShare]'ReadWrite,Delete')
$qar = New-Object GzsTool.Core.Qar.QarFile
$qar.Read($fs)
foreach ($e in $qar.Entries) {
    if ($e.FilePath -notmatch $Match) { continue }
    if ($Find) {
        $c = $e.GetType().GetMethod('Export', $flags).Invoke($e, [object[]]@(,$fs.PSObject.BaseObject))
        $s = $c.DataStream.Invoke(); $m = New-Object IO.MemoryStream; $s.CopyTo($m); $s.Close()
        $hits = [regex]::Matches([Text.Encoding]::GetEncoding(28591).GetString($m.ToArray()), $Find)
        if ($hits.Count) { "{0}  {1}" -f $e.FilePath, (($hits | ForEach-Object Value | Sort-Object -Unique) -join ', ') }
        continue
    }
    "{0}  {1}" -f $e.UncompressedSize, $e.FilePath
    if (-not $Out) { continue }
    $c = $e.GetType().GetMethod('Export', $flags).Invoke($e, [object[]]@(,$fs.PSObject.BaseObject))
    $target = Join-Path $Out ($e.FilePath.TrimStart('/','\'))
    [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($target))
    $s = $c.DataStream.Invoke(); $o = [IO.File]::Create($target); $s.CopyTo($o); $o.Close(); $s.Close()
    if ($Unpack -and $target -match '\.fpkd?$') {
        $pf = [IO.File]::OpenRead($target); $fpk = New-Object GzsTool.Core.Fpk.FpkFile; $fpk.Read($pf)
        foreach ($fc in $fpk.ExportFiles($pf)) {
            $ft = Join-Path ($target + '_') ($fc.FileName.TrimStart('/','\'))
            [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($ft))
            $s = $fc.DataStream.Invoke(); $o = [IO.File]::Create($ft); $s.CopyTo($o); $o.Close(); $s.Close()
            "    $($fc.FileName)"
        }
        $pf.Close()
    }
}
$fs.Close()
