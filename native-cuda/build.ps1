# Run from PowerShell 7. Dependencies are local to this directory.
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
Set-Location $PSScriptRoot
$ff = Split-Path (Get-Command ffmpeg.exe).Source
$libs = python -I -c "import importlib.util,pathlib;print(pathlib.Path(importlib.util.find_spec('nvvfx').origin).parent/'libs')"
if (!(Test-Path "$libs\nvVFXVideoFrameGeneration.dll")) { throw 'Install nvidia-vfx with the VideoFrameGeneration feature.' }
New-Item -ItemType Directory build\deps -Force | Out-Null
Set-Location build\deps
function Get-SourceArchive($repo, $tag, $file, $hash, $folder) {
    if (!(Test-Path $file)) {
        curl.exe -fsSL --retry 2 "https://codeload.github.com/$repo/tar.gz/refs/tags/$tag" -o $file
    }
    if ((Get-FileHash $file).Hash -ne $hash) { throw "Unexpected archive digest for $repo" }
    if (!(Test-Path $folder)) { tar.exe -xf $file }
}
Get-SourceArchive 'mpv-player/mpv' v0.41.0 mpv.tar.gz EE21092A5EE427353392360929DC64645C54479AEFDB5BABC5CFBB5FAD626209 mpv-0.41.0
Get-SourceArchive 'FFmpeg/FFmpeg' n8.0 ff8.tar.gz DD4030DBFDC34D9FF255A116BDD1CAADE42500AC2981EFA27F8B151CC54C7B9E FFmpeg-n8.0
if (!(Test-Path meson-tools\bin\meson.exe)) { python -m pip install --target meson-tools meson==1.13.1 }
if (!(Test-Path ucrt64\installed.sha256) -or
    (Get-FileHash ucrt64\installed.sha256).Hash -ne (Get-FileHash ..\..\ucrt64.sha256).Hash) {
    python ..\..\packages.py
}
python ..\..\configure.py
$env:PYTHONPATH="$pwd\meson-tools"
$env:Path="$pwd\ucrt64\bin;$pwd\meson-tools\bin;$env:Path"
$env:CC='gcc'
$env:TEMP="$pwd"
$env:TMP="$pwd"
$extra = @()
if (Test-Path ..\mpv\build.ninja) { $extra = @('--reconfigure','--clearcache') }
meson setup ../mpv mpv-0.41.0 --buildtype=release -Dlibmpv=false -Dlua=disabled -Dcuda-hwaccel=enabled -Dcuda-interop=enabled -Dvulkan=enabled -Dwasapi=enabled -Dwin32-subsystem=console -Dc_std=gnu17 @extra
ninja -C ../mpv -j6
Set-Location $PSScriptRoot
.\cuda.cmd
@($libs,$ff) | Set-Content build\runtime.txt -Encoding utf8
& "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319\csc.exe" /nologo /target:winexe /platform:x64 /out:VFGNative.exe /reference:System.Windows.Forms.dll /reference:System.Web.Extensions.dll Launcher.cs
# mpv allocates OSD strings that libass frees. Both must use UCRT.
Copy-Item -LiteralPath build\deps\ucrt64\bin\libass-9.dll -Destination build\mpv\libass-9.dll -Force
$env:Path="$libs;$pwd\build\deps\ucrt64\bin;$ff;$env:Path"
if (!(.\build\mpv\mpv.exe --no-config --vf=help | Select-String 'vfg_cuda')) { throw 'Native filter missing' }
Write-Host 'Built VFGNative.exe'
