// SPDX-License-Identifier: GPL-2.0-or-later
/* The Android app's Python program (its build kit, tools/package_android.sh): CPython's own
 * main, as the "python3" program does on a PC. It goes into the app as libpython_exe.so in its
 * native library folder, the only place an app may run programs from, beside libpython3.x.so
 * from python.org's Android release. The build's scripts run with it (cpu/game_build.cpp), and
 * start it again for their steps through sys.executable, which is this file's path. Python's
 * standard library is unpacked into the app's folder (PYTHONHOME, set by the app before it
 * starts a build: platform/android/app_jni.cpp setBuildEnv). */
#include <Python.h>

int main(int argc, char** argv) { return Py_BytesMain(argc, argv); }
