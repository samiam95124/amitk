@echo off
rem ############################################################################
rem #
rem # Configure script for Petit-Ami (Windows)
rem #
rem # Checks that the tools and the development libraries the build needs are
rem # on the machine, and installs the libraries that are missing. The build
rem # is by MinGW gcc, usually from MSYS2, and the libraries come from MSYS2's
rem # pacman: when pacman is on the path the missing ones are installed, and
rem # otherwise the pacman command to run is printed.
rem #
rem # The required set is what the default "make" target links against. The
rem # tests need nothing beyond it on Windows.
rem #
rem # Options:
rem #
rem # --check   Report what is missing and install nothing.
rem # --help    Print this.
rem #
rem ############################################################################

setlocal EnableDelayedExpansion

set check=0
for %%x in (%*) do (

    if "%%x" == "--check" (

        set check=1

    ) else if "%%x" == "--help" (

        echo Configure program for Petit-Ami
        echo.
        echo configure [--check]
        echo.
        echo Checks for the tools and development libraries the build needs and
        echo installs the missing libraries. --check reports and installs nothing.
        exit /b 0

    ) else (

        echo *** Option not recognized: %%x
        echo Terminating
        exit /b 1

    )

)

rem
rem Determine if needed programs exist. The only fatal one is gcc, because we
rem need that to compile Petit-Ami. The rest will impact the running of various
rem test and build scripts.
rem
rem g++ builds the C++ bindings and programs of the default make target. bash
rem runs the regression script, which bin\regress.bat hands over to, and cmp
rem is what that script compares with.
rem
set missingtools=
set nodiffutils=0
for %%t in (grep diff cmp sed rm cp mv ls tar make ar g++ bash) do (

    where /q %%t || (

        echo *** No %%t was found
        if "%%t" == "diff" set nodiffutils=1
        if "%%t" == "cmp" set nodiffutils=1
        set missingtools=!missingtools! %%t

    )

)

rem
rem diff and cmp come in a package neither the MSYS2 base install nor the
rem MinGW toolchain has
rem
if "%nodiffutils%" == "1" (

    echo     diff and cmp come in the MSYS2 package diffutils, which may not be
    echo     installed: try pacman -S diffutils
    echo     Or the MSYS2 usr\bin directory may not be on the path.

)

where /q gcc
if %errorlevel% neq 0 (

    echo *** Aborting: cannot complete without a gcc compiler
    exit /b 1

)

rem
rem Find the MSYS2 package prefix. The compiler's target gives i686 for a 32
rem bit toolchain, x86_64 otherwise. The 64 bit environments share that target
rem and differ in where they are installed, so the directory the compiler is
rem in tells them apart: ucrt64 and clang64 carry packages of their own names.
rem
set prefix=mingw-w64-x86_64
for /f "delims=" %%m in ('gcc -dumpmachine') do set machine=%%m
echo %machine% | findstr /b /c:"i686" >nul && set prefix=mingw-w64-i686
set gccpath=
for /f "delims=" %%p in ('where gcc') do if not defined gccpath set gccpath=%%p
if /i not "!gccpath:\ucrt64\=!" == "!gccpath!" set prefix=mingw-w64-ucrt-x86_64
if /i not "!gccpath:\clang64\=!" == "!gccpath!" set prefix=mingw-w64-clang-x86_64

rem
rem The libraries the build needs: a header each, and the package it comes in.
rem Each header is probed by compiling an include of it, so the check is of
rem the compiler's own include path, whatever toolchain it is.
rem
set probe=%TEMP%\ami_configure_probe.c
set missingreq=
call :checkheader openssl/ssl.h %prefix%-openssl
call :checkheader png.h %prefix%-libpng
call :checkheader zlib.h %prefix%-zlib
if exist "%probe%" del "%probe%"

rem
rem Install the libraries that are missing, or say what they are
rem
if "%missingreq%" == "" (

    echo All required libraries are installed

) else (

    echo Required libraries not installed:%missingreq%
    where /q pacman
    if !errorlevel! neq 0 (

        echo Install them from an MSYS2 shell with:
        echo     pacman -S --needed%missingreq%

    ) else if "%check%" == "1" (

        echo Install them with:
        echo     pacman -S --needed%missingreq%

    ) else (

        pacman -S --needed --noconfirm%missingreq%

    )

)

if not "%missingreq%" == "" if "%check%" == "1" (

    echo Configure found missing libraries
    exit /b 1

)

rem the carets keep the mark from delayed expansion, which would take it
echo Configure completed^^!
exit /b 0

rem
rem Check a header compiles: %1 the header, %2 the package that carries it.
rem Adds the package to the missing list when it does not.
rem
:checkheader
echo #include ^<%1^> > "%probe%"
gcc -fsyntax-only "%probe%" >nul 2>&1
if %errorlevel% neq 0 (

    echo *** No %1 was found: package %2
    set missingreq=%missingreq% %2

)
exit /b 0
