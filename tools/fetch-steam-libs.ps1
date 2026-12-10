# Downloads JavaSteam (Steam login + depot download, used by the launcher's "Download from Steam")
# and everything it needs at run time from Maven Central into E:\bl2vr\maven (jars only).
# A tiny resolver: follows compile/runtime dependencies in each POM (parent POMs for versions
# and properties), newest version wins on a clash. Prints the list it settled on.
param([string]$Out = 'E:\bl2vr\maven',
      [string[]]$Roots = @('in.dragonbra:javasteam-depotdownloader:1.8.0', 'org.tukaani:xz:1.10',
                           'com.github.luben:zstd-jni:1.5.7-4@aar',
                           # JavaSteam's CryptoHelper loads SpongyCastle on Android (BouncyCastle on PCs)
                           'com.madgag.spongycastle:prov:1.58.0.0',
                           # QR codes for the Steam sign-in
                           'io.nayuki:qrcodegen:1.8.0'))
$ErrorActionPreference = 'Stop'; $ProgressPreference = 'SilentlyContinue'
$repo = 'https://repo1.maven.org/maven2'
New-Item -ItemType Directory -Force $Out, "$Out\pom" | Out-Null
$pomCache = @{}
function Get-Pom([string]$g, [string]$a, [string]$v) {
    $k = "${g}:${a}:${v}"
    if ($pomCache.ContainsKey($k)) { return $pomCache[$k] }
    $f = "$Out\pom\$a-$v.pom"
    if (-not (Test-Path -LiteralPath $f)) {
        Invoke-WebRequest "$repo/$($g.Replace('.','/'))/$a/$v/$a-$v.pom" -OutFile $f -UseBasicParsing
    }
    [xml]$x = [IO.File]::ReadAllText($f)
    $pomCache[$k] = $x
    return $x
}
# properties and managed versions along the parent chain
function Get-Model([string]$g, [string]$a, [string]$v) {
    $props = @{ 'project.version' = $v; 'project.groupId' = $g; 'pom.version' = $v }
    $managed = @{}
    $chain = @()
    $cg = $g; $ca = $a; $cv = $v
    while ($cg) {
        $p = Get-Pom $cg $ca $cv; $chain += ,$p
        $par = $p.project.parent
        if ($par) { $cg = $par.groupId; $ca = $par.artifactId; $cv = $par.version } else { $cg = $null }
    }
    [array]::Reverse($chain)
    foreach ($p in $chain) {
        if ($p.project.properties) { foreach ($n in $p.project.properties.ChildNodes) { if ($n.LocalName) { $props[$n.LocalName] = $n.InnerText } } }
        if ($p.project.dependencyManagement) {
            foreach ($d in $p.project.dependencyManagement.dependencies.dependency) { $managed["$($d.groupId):$($d.artifactId)"] = $d.version }
        }
    }
    return @{ props = $props; managed = $managed; pom = $chain[-1] }
}
function Expand([string]$s, $props) {
    for ($i = 0; $i -lt 5 -and $s -match '\$\{([^}]+)\}'; $i++) { $s = $s.Replace("`${$($matches[1])}", [string]$props[$matches[1]]) }
    return $s
}
function Vkey([string]$v) { ($v -split '[.-]' | ForEach-Object { if ($_ -match '^\d+$') { $_.PadLeft(6, '0') } else { $_ } }) -join '.' }

$chosen = @{}   # g:a -> @{v; ext}
$queue = New-Object System.Collections.Queue
foreach ($r in $Roots) { $queue.Enqueue($r) }
while ($queue.Count) {
    $c = $queue.Dequeue(); $ext = 'jar'
    if ($c -match '@(\w+)$') { $ext = $matches[1]; $c = $c -replace '@\w+$', '' }
    $g, $a, $v = $c -split ':'
    $ga = "${g}:${a}"
    if ($chosen.ContainsKey($ga) -and (Vkey $chosen[$ga].v) -ge (Vkey $v)) { continue }
    $chosen[$ga] = @{ v = $v; ext = $ext }
    $m = Get-Model $g $a $v
    foreach ($d in $m.pom.project.dependencies.dependency) {
        $scope = if ($d.scope) { $d.scope } else { 'compile' }
        if ($scope -notin 'compile', 'runtime' -or $d.optional -eq 'true') { continue }
        $dg = Expand $d.groupId $m.props; $da = Expand $d.artifactId $m.props
        $dv = if ($d.version) { Expand $d.version $m.props } else { Expand $m.managed["${dg}:${da}"] $m.props }
        if (-not $dv -or $dv -match '^\[') { Write-Host "  skip ${dg}:${da} (no version '$dv')"; continue }
        if ($da -match '^kotlin-stdlib-jdk[78]$|^kotlin-stdlib-common$|annotations$') { }   # kept: small
        $queue.Enqueue("${dg}:${da}:${dv}")
    }
}
$total = 0
foreach ($ga in ($chosen.Keys | Sort-Object)) {
    $g, $a = $ga -split ':'; $v = $chosen[$ga].v; $ext = $chosen[$ga].ext
    $p = Get-Pom $g $a $v
    $pk = if ($p.project.packaging) { $p.project.packaging } else { 'jar' }
    if ($pk -eq 'pom' -and $ext -eq 'jar') { continue }        # BOMs / parents only
    $f = "$Out\$a-$v.$ext"
    if (-not (Test-Path -LiteralPath $f)) {
        Invoke-WebRequest "$repo/$($g.Replace('.','/'))/$a/$v/$a-$v.$ext" -OutFile $f -UseBasicParsing
    }
    $len = (Get-Item -LiteralPath $f).Length; $total += $len
    "{0,-55} {1,10:n0} KB" -f "${ga}:${v}", ($len / 1KB)
}
"total {0:n1} MB" -f ($total / 1MB)
