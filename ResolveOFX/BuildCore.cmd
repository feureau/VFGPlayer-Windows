@echo off
setlocal
cd /d "%~dp0" || exit /b 1

set "VCVARS=C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
if not exist "%VCVARS%" (
    echo VS 2022 Build Tools vcvars64.bat not found at "%VCVARS%".
    exit /b 1
)
call "%VCVARS%" >nul || exit /b 1

set "NVCC="
for /f "delims=" %%I in ('where nvcc 2^>nul') do if not defined NVCC set "NVCC=%%I"
if not defined NVCC (
    if exist "C:\Program Files\NVIDIA GPU Computing Toolkit\CUDA\v13.4\bin\nvcc.exe" set "NVCC=C:\Program Files\NVIDIA GPU Computing Toolkit\CUDA\v13.4\bin\nvcc.exe"
)
if not defined NVCC (
    if exist "C:\Program Files\NVIDIA GPU Computing Toolkit\CUDA\v12.8\bin\nvcc.exe" set "NVCC=C:\Program Files\NVIDIA GPU Computing Toolkit\CUDA\v12.8\bin\nvcc.exe"
)
if not exist "%NVCC%" (
    echo nvcc.exe not found. Install CUDA Toolkit 12.x+.
    exit /b 1
)
for %%A in ("%NVCC%") do for %%B in ("%%~dpA..") do set "CUDA_HOME=%%~fB"
set "CUDA_INC=%CUDA_HOME%\include"
set "CUDA_LIB=%CUDA_HOME%\lib\x64"
if not exist "%CUDA_INC%\cuda_runtime.h" (
    echo cuda_runtime.h not found at "%CUDA_INC%\cuda_runtime.h".
    exit /b 1
)

set "OFX_ROOT=C:\ProgramData\Blackmagic Design\DaVinci Resolve\Support\Developer\OpenFX"
if not exist "%OFX_ROOT%\OpenFX-1.4\include\ofxCore.h" (
    echo DaVinci Resolve OpenFX SDK not found at "%OFX_ROOT%".
    exit /b 1
)

cl
"%NVCC%" --version
set OFX_ROOT
set "BUILD=build"
set "OBJ=%BUILD%\obj"
set "WIN64=%BUILD%\MaxineVFG.ofx.bundle\Contents\Win64"
if not exist "%OBJ%" mkdir "%OBJ%" || exit /b 1
if not exist "%WIN64%\nvvfx_libs" mkdir "%WIN64%\nvvfx_libs" || exit /b 1

echo [1/4] Compiling CUDA kernels...
"%NVCC%" -std=c++17 -O2 -Xcompiler "/MD /EHsc" -c CudaKernel.cu -o "%OBJ%\CudaKernel.obj" || exit /b 1

echo [2/4] Compiling OpenFX Support and Maxine VFG plugin...
set CXXFLAGS=/nologo /std:c++17 /O2 /MD /EHsc /DWIN32 /D_WINDOWS /D_USRDLL /DNDEBUG /DNOMINMAX /I"%OFX_ROOT%\OpenFX-1.4\include" /I"%OFX_ROOT%\Support\include" /I"%CUDA_INC%" /I.
cl %CXXFLAGS% /c "%OFX_ROOT%\Support\Library\ofxsCore.cpp" /Fo"%OBJ%\ofxsCore.obj" || exit /b 1
cl %CXXFLAGS% /c "%OFX_ROOT%\Support\Library\ofxsImageEffect.cpp" /Fo"%OBJ%\ofxsImageEffect.obj" || exit /b 1
cl %CXXFLAGS% /c "%OFX_ROOT%\Support\Library\ofxsInteract.cpp" /Fo"%OBJ%\ofxsInteract.obj" || exit /b 1
cl %CXXFLAGS% /c "%OFX_ROOT%\Support\Library\ofxsLog.cpp" /Fo"%OBJ%\ofxsLog.obj" || exit /b 1
cl %CXXFLAGS% /c "%OFX_ROOT%\Support\Library\ofxsMultiThread.cpp" /Fo"%OBJ%\ofxsMultiThread.obj" || exit /b 1
cl %CXXFLAGS% /c "%OFX_ROOT%\Support\Library\ofxsParams.cpp" /Fo"%OBJ%\ofxsParams.obj" || exit /b 1
cl %CXXFLAGS% /c "%OFX_ROOT%\Support\Library\ofxsProperty.cpp" /Fo"%OBJ%\ofxsProperty.obj" || exit /b 1
cl %CXXFLAGS% /c "%OFX_ROOT%\Support\Library\ofxsPropertyValidation.cpp" /Fo"%OBJ%\ofxsPropertyValidation.obj" || exit /b 1
cl %CXXFLAGS% /c MaxineEngine.cpp /Fo"%OBJ%\MaxineEngine.obj" || exit /b 1
cl %CXXFLAGS% /c MaxineVFGPlugin.cpp /Fo"%OBJ%\MaxineVFGPlugin.obj" || exit /b 1

link /nologo /DLL /OUT:"%WIN64%\MaxineVFG.ofx" "%OBJ%\CudaKernel.obj" "%OBJ%\MaxineEngine.obj" "%OBJ%\MaxineVFGPlugin.obj" "%OBJ%\ofxsCore.obj" "%OBJ%\ofxsImageEffect.obj" "%OBJ%\ofxsInteract.obj" "%OBJ%\ofxsLog.obj" "%OBJ%\ofxsMultiThread.obj" "%OBJ%\ofxsParams.obj" "%OBJ%\ofxsProperty.obj" "%OBJ%\ofxsPropertyValidation.obj" /LIBPATH:"%CUDA_LIB%" cudart_static.lib kernel32.lib user32.lib || exit /b 1

echo [3/4] Copying Maxine VFX runtime DLLs...
for /f "delims=" %%D in ('python -c "import nvvfx, pathlib; print(pathlib.Path(nvvfx.__file__).parent / 'libs')"') do set "NVVFX_LIBS=%%D"
if not exist "%NVVFX_LIBS%\NVVideoEffects.dll" (
    echo Could not locate nvvfx\libs\NVVideoEffects.dll via Python.
    exit /b 1
)
copy /y "%NVVFX_LIBS%\*.dll" "%WIN64%\nvvfx_libs\" >nul || exit /b 1

echo [4/4] Building and running standalone C++/CUDA test...
cl %CXXFLAGS% /Fo"%BUILD%\test_maxine_ofx.obj" test_maxine_ofx.cpp "%OBJ%\MaxineEngine.obj" "%OBJ%\CudaKernel.obj" /Fe:"%BUILD%\test_maxine_ofx.exe" /link /LIBPATH:"%CUDA_LIB%" cudart_static.lib kernel32.lib user32.lib || exit /b 1
set "MAXINE_VFG_LIBS=%CD%\%WIN64%\nvvfx_libs"
echo TEST_BEGIN
"%BUILD%\test_maxine_ofx.exe" || exit /b 1
echo TEST_PASS

echo.
echo Build succeeded: %WIN64%\MaxineVFG.ofx
echo Run Install.cmd to install into C:\Program Files\Common Files\OFX\Plugins\MaxineVFG.ofx.bundle
exit /b 0
