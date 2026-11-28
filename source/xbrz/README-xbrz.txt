xBRZ (xbrz.cpp, xbrz.h, xbrz_config.h)
======================================

The scaler of Zenju, from the HqMAME project (https://sourceforge.net/projects/xbrz/).
Copyright (C) Zenju (zenju AT gmx DOT de) - All Rights Reserved.

License: GNU General Public License version 3 (see the header of xbrz.h, which also gives
the special exception for linking with MAME). The text of the license is at
https://www.gnu.org/licenses/gpl-3.0.html

IMPORTANT before you distribute a program that contains it
----------------------------------------------------------
* A program built with xbrz/ in it (the default, XBRZ=1 in Makefile.win32) must be offered
  under the GPL version 3 together with its source code.
* FinalBurn Neo, whose libretro core this program loads, has its own non-commercial license.
  The core is a separate file (a DLL loaded at run time) that is not part of this program,
  but read both licenses and decide for yourself whether you can distribute them together.
* To leave xBRZ out completely, build with XBRZ=0: the xBRZ render filters are then missing,
  the program needs no C++ compiler and contains none of this code.

This note was written by the front end's author as a pointer; it is not the license. If the
original README-xbrz.txt of the Genesis Plus EX project is available, use it instead.
