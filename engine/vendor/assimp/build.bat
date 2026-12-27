@echo off
setlocal enableextensions enabledelayedexpansion

set "ROOT=%~dp0"
set "SRC=%ROOT%src"
set "OUT_LIB=%ROOT%lib"
set "ASSIMP_TAG=v6.0.5"

REM The staged headers in vendor/assimp/include/ are tracked in git and pinned
REM to %ASSIMP_TAG%. If you bump the tag, re-stage include/ from the new clone
REM (src\include + the generated config.h/revision.h from the build dir).

REM -- 1. Fetch -----------------------------------------------------------------
if exist "%SRC%\CMakeLists.txt" goto SkipClone
echo [assimp] Cloning assimp %ASSIMP_TAG% into %SRC% ...
git clone --depth 1 --branch %ASSIMP_TAG% https://github.com/assimp/assimp.git "%SRC%"
if errorlevel 1 goto GitError

:SkipClone
echo [assimp] Source present at %SRC% (skip clone).

REM -- 2. Configure + build (release only - the engine links the same
REM       libassimp.a in debug and release, matching the old checked-in lib) ---
set "FLAGS=-G Ninja -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DASSIMP_BUILD_TESTS=OFF -DASSIMP_BUILD_ASSIMP_TOOLS=OFF -DASSIMP_INSTALL=OFF -DASSIMP_BUILD_ZLIB=ON -DASSIMP_WARNINGS_AS_ERRORS=OFF"

echo [assimp] Configuring ...
cmake -S "%SRC%" -B "%SRC%\build-release" %FLAGS%
if errorlevel 1 goto ConfigError

echo [assimp] Building ...
cmake --build "%SRC%\build-release" --parallel
if errorlevel 1 goto BuildError

REM -- 3. Stage libs --------------------------------------------------------------
if not exist "%OUT_LIB%" mkdir "%OUT_LIB%"

echo [assimp] Copying libs ...
copy /Y "%SRC%\build-release\lib\libassimp.a" "%OUT_LIB%\libassimp.a" >nul
if errorlevel 1 goto StageAssimpError

REM assimp's bundled zlib target is `zlibstatic`; the engine links -lzlib, so
REM stage it under the name the Makefile expects.
if exist "%SRC%\build-release\contrib\zlib\libzlibstatic.a" (
  copy /Y "%SRC%\build-release\contrib\zlib\libzlibstatic.a" "%OUT_LIB%\libzlib.a" >nul
) else if exist "%SRC%\build-release\lib\libzlibstatic.a" (
  copy /Y "%SRC%\build-release\lib\libzlibstatic.a" "%OUT_LIB%\libzlib.a" >nul
) else (
  goto StageZlibError
)

if not exist "%OUT_LIB%\libassimp.a" goto StageAssimpError
if not exist "%OUT_LIB%\libzlib.a"   goto StageZlibError

REM -- 4. Clean up the source tree ------------------------------------------------
REM Only the staged lib/ is needed at engine build time; the clone + build tree
REM are throwaway. Re-running this script re-clones + rebuilds from scratch.
echo [assimp] Cleaning up source tree ...
if exist "%SRC%" rmdir /S /Q "%SRC%"

echo [assimp] Done.
endlocal
exit /b 0

:GitError
echo [assimp] ERROR: git clone failed.
endlocal
exit /b 1

:ConfigError
echo [assimp] ERROR: cmake configure failed.
endlocal
exit /b 1

:BuildError
echo [assimp] ERROR: cmake build failed.
endlocal
exit /b 1

:StageAssimpError
echo [assimp] ERROR: libassimp.a not staged into %OUT_LIB%.
endlocal
exit /b 1

:StageZlibError
echo [assimp] ERROR: bundled zlib static lib not found/staged into %OUT_LIB%.
endlocal
exit /b 1
