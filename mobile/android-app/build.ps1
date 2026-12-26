# 构建 NetPen 手机版 APK（不依赖 Gradle）
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $root

$sdk = 'C:\Android\sdk'
$bt = Join-Path $sdk 'build-tools\34.0.0'
$platform = Join-Path $sdk 'platforms\android-34\android.jar'
$jdk = 'C:\Program Files\Microsoft\jdk-17.0.21.103-hotspot'
$javac = Join-Path $jdk 'bin\javac.exe'
$keytool = Join-Path $jdk 'bin\keytool.exe'

$build = Join-Path $root 'build'
if (Test-Path $build) { Remove-Item -Recurse -Force $build }
New-Item -ItemType Directory -Force -Path "$build\gen","$build\classes","$build\dex" | Out-Null

Write-Host "== aapt2 compile/link =="
& "$bt\aapt2.exe" compile --dir "$root\res" -o "$build\res.zip"
if ($LASTEXITCODE -ne 0) { throw "aapt2 compile failed" }
& "$bt\aapt2.exe" link -o "$build\base.apk" -I $platform --manifest "$root\AndroidManifest.xml" -R "$build\res.zip" --java "$build\gen" --auto-add-overlay
if ($LASTEXITCODE -ne 0) { throw "aapt2 link failed" }

Write-Host "== javac =="
$sources = @()
$sources += Get-ChildItem -Recurse -Filter *.java "$root\src" | ForEach-Object { $_.FullName }
$sources += Get-ChildItem -Recurse -Filter *.java "$build\gen" | ForEach-Object { $_.FullName }
& $javac -encoding UTF-8 -source 8 -target 8 -bootclasspath $platform -d "$build\classes" -Xlint:-options $sources
if ($LASTEXITCODE -ne 0) { throw "javac failed" }

Write-Host "== d8 =="
& "$jdk\bin\jar.exe" cf "$build\classes.jar" -C "$build\classes" .
if ($LASTEXITCODE -ne 0) { throw "jar failed" }
& cmd /c "`"$bt\d8.bat`" --lib `"$platform`" --release --min-api 29 --output `"$build\dex`" `"$build\classes.jar`""
if ($LASTEXITCODE -ne 0) { throw "d8 failed" }

Write-Host "== package =="
Copy-Item "$build\base.apk" "$build\unaligned.apk" -Force
$py = @"
import zipfile
z = zipfile.ZipFile(r'$build\unaligned.apk', 'a', zipfile.ZIP_DEFLATED)
z.write(r'$build\dex\classes.dex', 'classes.dex')
z.close()
"@
$py | Set-Content -Encoding UTF8 "$build\adddex.py"
python "$build\adddex.py"
if ($LASTEXITCODE -ne 0) { throw "add dex failed" }

& "$bt\zipalign.exe" -f 4 "$build\unaligned.apk" "$build\aligned.apk"
if ($LASTEXITCODE -ne 0) { throw "zipalign failed" }

$ks = Join-Path $root 'netpen-release.keystore'
if (-not (Test-Path $ks)) {
    & $keytool -genkeypair -v -keystore $ks -alias netpen -keyalg RSA -keysize 2048 -validity 10000 -storepass netpen123 -keypass netpen123 -dname "CN=NetPen Mobile, OU=NetPen, O=NetPen, L=Foshan, S=Guangdong, C=CN"
    if ($LASTEXITCODE -ne 0) { throw "keytool failed" }
}
Write-Host "== sign =="
$signed = Join-Path $build 'signed.apk'
& cmd /c "`"$bt\apksigner.bat`" sign --ks `"$ks`" --ks-pass pass:netpen123 --key-pass pass:netpen123 --ks-key-alias netpen --out `"$signed`" `"$build\aligned.apk`""
if ($LASTEXITCODE -ne 0) { throw "apksigner failed" }
& cmd /c "`"$bt\apksigner.bat`" verify --print-certs `"$signed`""
if ($LASTEXITCODE -ne 0) { throw "apksigner verify failed" }
$outApk = Join-Path $root 'NetPen-Mobile.apk'
Copy-Item $signed $outApk -Force
Write-Host "== done: $outApk =="
Get-Item $outApk | Select-Object FullName, Length