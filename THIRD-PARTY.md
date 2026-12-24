# Third-party software in the Windows download

The Windows archive contains `libusb-1.0.dll` next to `lbe-142x.exe`. It is an
unmodified file:

- MSVC builds: from the official [libusb 1.0.29 release](https://github.com/libusb/libusb/releases/tag/v1.0.29)
- MinGW builds: from the MSYS2 package `mingw-w64-ucrt-x86_64-libusb`

libusb is licensed under the GNU Lesser General Public License, version 2.1 or
later ([licenses/LGPL-2.1.txt](licenses/LGPL-2.1.txt)). Its source code is at
<https://github.com/libusb/libusb>. You can replace the DLL with your own build
of libusb 1.0.

The GNU/Linux packages contain no third-party code.
