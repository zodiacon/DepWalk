@echo off
rem Builds the test fixtures with the tools of the Visual Studio environment that runs it.
rem build.cmd <output folder> <intermediate folder> <x64|x86> (the folders not ending with a backslash)
setlocal
set SRC=%~dp0
set OUT=%~1
set OBJ=%~2
set MACHINE=%~3
if not exist "%OUT%\Gone" mkdir "%OUT%\Gone"
if not exist "%OBJ%" mkdir "%OBJ%"
set CLFLAGS=/nologo /c /O1 /GS- /W3
set DLLFLAGS=/nologo /dll /noentry /nodefaultlib /incremental:no /manifest:no

call :dll FixtureGone "%OUT%\Gone" || exit /b 1
call :dll FixtureDelay "%OUT%" || exit /b 1
lib /nologo "/def:%SRC%StubKernel32.def" "/out:%OBJ%\StubKernel32.lib" /machine:%MACHINE% >nul || exit /b 1
lib /nologo "/def:%SRC%StubGone.def" "/out:%OBJ%\StubGone.lib" /machine:%MACHINE% >nul || exit /b 1
call :dll FixtureLib "%OUT%" "%OBJ%\StubKernel32.lib" "%OBJ%\StubGone.lib" || exit /b 1
call :exe FixtureApp "%OBJ%\FixtureLib.lib" "%OBJ%\FixtureGone.lib" "%OBJ%\FixtureDelay.lib" || exit /b 1
rem dependent load flags: System32 only, so FixtureLib beside it isn't found; then the application's folder too
cl %CLFLAGS% /MT "/Fo%OBJ%\FixtureFlags.obj" "%SRC%FixtureFlags.cpp" || exit /b 1
link /nologo /incremental:no /subsystem:console /dependentloadflag:0x800 "/out:%OUT%\FixtureFlags.exe" "%OBJ%\FixtureFlags.obj" "%OBJ%\FixtureLib.lib" || exit /b 1
link /nologo /incremental:no /subsystem:console /dependentloadflag:0xA00 "/out:%OUT%\FixtureFlagsApp.exe" "%OBJ%\FixtureFlags.obj" "%OBJ%\FixtureLib.lib" || exit /b 1
cl %CLFLAGS% /Zl "/Fo%OBJ%\FixtureClean.obj" "%SRC%FixtureClean.cpp" || exit /b 1
link /nologo /incremental:no /nodefaultlib /entry:Start /subsystem:console "/out:%OUT%\FixtureClean.exe" "%OBJ%\FixtureClean.obj" "%OBJ%\FixtureLib.lib" || exit /b 1
rem with a PDB, unoptimized, so the profiler's callers are named after its functions
cl /nologo /c /Od /GS- /W3 /MT /Zi "/Fd%OBJ%\FixtureRun.compile.pdb" "/Fo%OBJ%\FixtureRun.obj" "%SRC%FixtureRun.cpp" || exit /b 1
link /nologo /incremental:no /debug /subsystem:console "/pdb:%OUT%\FixtureRun.pdb" "/out:%OUT%\FixtureRun.exe" "%OBJ%\FixtureRun.obj" || exit /b 1
exit /b 0

rem :dll <name> <output folder> [libraries...]: no C runtime and no entry point, so the DLL imports nothing
:dll
cl %CLFLAGS% /Zl "/Fo%OBJ%\%1.obj" "%SRC%%1.cpp" || exit /b 1
link %DLLFLAGS% "/def:%SRC%%1.def" "/out:%~2\%1.dll" "/implib:%OBJ%\%1.lib" "%OBJ%\%1.obj" %3 %4 || exit /b 1
exit /b 0

rem :exe <name> <import libraries...>: the static C runtime, which imports only from kernel32
:exe
cl %CLFLAGS% /MT "/Fo%OBJ%\%1.obj" "%SRC%%1.cpp" || exit /b 1
link /nologo /incremental:no /subsystem:console "/out:%OUT%\%1.exe" "%OBJ%\%1.obj" %2 %3 %4 delayimp.lib /delayload:FixtureDelay.dll || exit /b 1
exit /b 0
