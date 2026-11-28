A small program that runs the real netplay.c as host ("nettest.exe h <pcs>", pcs 2 to 4) and as guests ("nettest.exe g", one for
each other PC) over localhost, and prints the four pads and the extras each PC sees. With a third argument ("nettest.exe h 2 drop"
and "nettest.exe g 2 drop") the host cuts the connection at frame 100 (two PCs only, built with -DNP_TEST): the session has to get it back
and go on with the same pads on both sides.
Build (MinGW):
  x86_64-w64-mingw32-gcc -DNP_TEST -I.. -o nettest.exe nettest.c ../../netplay.c ../../upnp.c -lws2_32 -liphlpapi -lole32 -loleaut32 -luuid
Run everything: tools/selftest.sh (needs MinGW-w64 and Wine).
