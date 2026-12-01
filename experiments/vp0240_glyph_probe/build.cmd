@echo off
setlocal
for %%I in ("%~dp0..\..") do set "VP_PROBE_ROOT=%%~fI"
set "VP_BETA_COMMIT=24635341653800ce78520e51b77741abf4e072f0"
git -C "%VP_PROBE_ROOT%" merge-base --is-ancestor %VP_BETA_COMMIT% HEAD
if errorlevel 1 (echo Current HEAD does not descend from the verified beta & exit /b 1)
git -C "%VP_PROBE_ROOT%" diff --quiet %VP_BETA_COMMIT% -- src/VideoProcessor-Lib
if errorlevel 1 (echo Beta library source differs from the compiled reference & exit /b 1)
if not exist "%VP_PROBE_ROOT%\x64\Release\VideoProcessor-Lib.lib" (echo Missing beta Release library & exit /b 1)
for /f "skip=1" %%i in ('certutil -hashfile "%VP_PROBE_ROOT%\x64\Release\VideoProcessor-Lib.lib" SHA256') do if not defined VP_LIBRARY_HASH set "VP_LIBRARY_HASH=%%i"
if /I not "%VP_LIBRARY_HASH%"=="6BDDD7D16708C0F9F0D03C41B5236B735F4C88AAE770D675EB04E80DD373BAF9" (echo Beta library hash mismatch; verify build provenance before repinning & exit /b 1)
if not exist "%VP_PROBE_ROOT%\artifacts\glyph-probe" mkdir "%VP_PROBE_ROOT%\artifacts\glyph-probe"
pushd "%VP_PROBE_ROOT%\artifacts\glyph-probe"
if errorlevel 1 exit /b 1
call "C:\Program Files\Microsoft Visual Studio\18\Professional\Common7\Tools\VsDevCmd.bat" -arch=x64 -host_arch=x64 -vcvars_ver=14.44.35207
if errorlevel 1 (popd & exit /b 1)
cl /nologo /O2 /MD /EHsc /std:c++17 /DNOMINMAX /I "%VP_PROBE_ROOT%\src\VideoProcessor-Lib" "%VP_PROBE_ROOT%\experiments\vp0240_glyph_probe\glyph_probe.cpp" "%VP_PROBE_ROOT%\x64\Release\VideoProcessor-Lib.lib" /Fe:GlyphProbe.exe /link /LTCG
set "VP_PROBE_EXIT=%ERRORLEVEL%"
popd
exit /b %VP_PROBE_EXIT%
