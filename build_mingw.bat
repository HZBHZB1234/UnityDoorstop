@echo off
REM ============================================================================
REM build_mingw.bat - PortableLethe doorstop (MinGW/gcc)
REM
REM Why gcc and not MSVC: the DLL links /NODEFAULTLIB (no CRT). MSVC needs
REM /Gs9999999 to drop __chkstk, which also removes the stack probe; large
REM frames then fault in uncommitted memory. gcc emits ___chkstk_ms itself and
REM -lgcc provides it.
REM
REM Upstream builds these two generated files from xmake/lua; we do it from
REM tools\gen_proxy.py (same output, no xmake required).
REM
REM Output: build\windows\x64\release\winhttp.dll
REM Pure ASCII on purpose (console code page 936 breaks CJK comments).
REM ============================================================================

setlocal

set "MINGW=E:\software\mingw64\bin"
if not exist "%MINGW%\gcc.exe" goto no_mingw

cd /d "%~dp0"

set "OUTDIR=build\windows\x64\release"
if not exist "%OUTDIR%" mkdir "%OUTDIR%"

echo [1/3] generating proxy stubs ...
python tools\gen_proxy.py .
if errorlevel 1 goto gen_failed

REM Single line: caret continuation inside `set "VAR=..."` truncates the value.
REM yyjson is vendored (src\windows\vendor) for launcher.json; file IO / incremental
REM reader / util helpers are compiled out (-Os keeps the DLL at ~305 KB).
REM miniz (vendored) provides the zip reader + inflate used by the framework self-update;
REM it is built as its own translation unit and only needs malloc/free/realloc/strlen/memcmp.
set SRCS=src\bootstrap.c src\config\common.c src\runtimes\globals.c src\util\paths.c src\windows\config.c src\windows\entrypoint.c src\windows\il2cpp_map.c src\windows\il2cpp_scan.c src\windows\logger.c src\windows\util.c src\windows\wincrt.c src\windows\limbus_page.c src\windows\limbus_draw.c src\windows\limbus_widgets.c src\windows\limbus_dashboard.c src\windows\limbus_json.c src\windows\limbus_settings.c src\windows\limbus_uninstall.c src\windows\limbus_i18n.c src\windows\limbus_hash.c src\windows\limbus_str.c src\windows\limbus_zip.c src\windows\limbus_http.c src\windows\limbus_update.c src\windows\limbus_update_ui.c src\windows\minhook\hook.c src\windows\minhook\buffer.c src\windows\minhook\trampoline.c src\windows\minhook\hde64.c src\windows\vendor\yyjson\yyjson.c src\windows\vendor\miniz\miniz.c build\proxy.c

set "CFLAGS=-shared -Os -I. -Isrc -Isrc/windows -Isrc/util -Isrc/config -Isrc/runtimes -DUNICODE -DVERBOSE -DYYJSON_DISABLE_FILE=1 -DYYJSON_DISABLE_INCR_READER=1 -DYYJSON_DISABLE_UTILS=1 -DNDEBUG -DMINIZ_NO_STDIO -DMINIZ_NO_TIME -DMINIZ_NO_ARCHIVE_WRITING_APIS -DMINIZ_NO_ZLIB_COMPATIBLE_NAMES -std=gnu11 -nostdlib -fno-tree-loop-distribute-patterns -Wno-error -Wno-error=int-conversion -Wno-error=incompatible-pointer-types -Wno-error=implicit-function-declaration -Wno-error=implicit-int -Wl,-e,DllEntry -Wl,--enable-stdcall-fixup -Wl,--no-seh"

REM Library order matters: -lgdi32/-luser32 must come after the objects.
REM bcrypt (SHA-256, CNG), shlwapi (path splitting, StrToInt) and msimg32 (GradientFill)
REM are OS system DLLs: no redistributable and no shipped file, only MinGW's import
REM libraries.
REM --gc-sections: -6,978 bytes (391,454 -> 384,476). All 87 .def exports and the 7
REM imported DLLs are unchanged after it (objdump -p on both builds).
REM Deliberately WITHOUT -ffunction-sections/-fdata-sections: on this pe/coff ld they
REM make the artifact BIGGER, not smaller -- the per-symbol sections are 16-byte aligned
REM each (+82 KB) and, worse, .bss.* stops being NOBITS, so ~680 KB of zero-filled
REM static buffers (g_manifest_text, g_bytes, ...) end up in the file: 384 KB -> 1.02 MB.
set "LIBS=-o %OUTDIR%\winhttp.dll build\dll.def -Wl,--gc-sections -lgcc -lkernel32 -luser32 -lshell32 -lgdi32 -lbcrypt -lshlwapi -lmsimg32 -ld2d1 -ldwrite -ldwmapi -lwindowscodecs -lole32 -luuid"

set "PATH=%MINGW%;%PATH%"

echo [2/3] compile + link ...
gcc %CFLAGS% %SRCS% %LIBS%
if errorlevel 1 goto build_failed

echo [3/3] artifact: %OUTDIR%\winhttp.dll
echo build ok
endlocal
exit /b 0

:no_mingw
echo [ERROR] gcc not found at %MINGW%\gcc.exe
endlocal
exit /b 1

:gen_failed
echo [ERROR] proxy generation failed (python + tools\gen_proxy.py)
endlocal
exit /b 1

:build_failed
echo [ERROR] build failed
endlocal
exit /b 1
