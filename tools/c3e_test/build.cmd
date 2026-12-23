@echo off
rem SPDX-License-Identifier: GPL-3.0-or-later
rem C3e acceptance tests: build c3e_test.exe against a tree's generators.
rem   build.cmd <TREE> <OUT>
rem TREE: the RecompArch tree (runtime\gx\shadergen.h/.cpp, ubershader.h/.cpp); OUT: output folder.
rem VKD3D_INCLUDE (optional): folder with the public vkd3d_shader.h and vkd3d_types.h; default
rem <tests>\..\reference\vkd3d\include. Runs vcvars64 when no Visual Studio environment is set.
rem Note: cmd keeps trailing spaces in "set": write "set VKD3D_INCLUDE=<dir>&& build.cmd ..." (no space
rem before &&) or set it on its own line; a trailing space makes vkd3d_shader.h "not found".
setlocal
if "%~2"=="" (
  echo usage: build.cmd ^<TREE^> ^<OUT^>
  exit /b 2
)
set "TREE=%~f1"
set "OUT=%~f2"
set "HERE=%~dp0"
if "%VKD3D_INCLUDE%"=="" set "VKD3D_INCLUDE=%HERE%..\reference\vkd3d\include"
set "VSROOT=C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools"
if "%VSCMD_VER%"=="" call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" >nul
set "CLANGCL=%VSROOT%\VC\Tools\Llvm\x64\bin\clang-cl.exe"
if not exist "%OUT%" mkdir "%OUT%"
"%CLANGCL%" /nologo /std:c++20 /EHsc /O2 /W3 /D_CRT_SECURE_NO_WARNINGS /DNOMINMAX ^
  /I"%TREE%\runtime\gx" /I"%TREE%\runtime" /I"%VKD3D_INCLUDE%" ^
  "%HERE%c3e_test.cpp" "%HERE%c3e_keys.cpp" "%HERE%c3e_compile.cpp" "%HERE%c3e_render.cpp" ^
  "%TREE%\runtime\gx\shadergen.cpp" "%TREE%\runtime\gx\ubershader.cpp" "%TREE%\runtime\gx\shader_language.cpp" ^
  /Fo"%OUT%\\" /Fe"%OUT%\c3e_test.exe" d3d11.lib d3dcompiler.lib dxguid.lib
exit /b %ERRORLEVEL%
