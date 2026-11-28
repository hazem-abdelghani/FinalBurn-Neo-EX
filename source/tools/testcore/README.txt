A stand-in libretro core (it also draws a square where a light gun points) for trying the program without a game set: it lists three options (two DIP switches and a frameskip), makes a
320x240 XRGB8888 picture whose colour follows the "Lives" option, and a silent sound. Build and use:

  x86_64-w64-mingw32-gcc -shared -O1 -I../../libretro -o fbneo_libretro-64.dll core.c

put the DLL in Plugins (instead of the real core) and open any zip. Not part of the program.
