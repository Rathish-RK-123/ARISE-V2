# Building ARISE

Configure out of source with CMake 3.28 or newer. GCC 13 on Ubuntu 24.04 and compatible ARM cross toolchains support the required C++20 baseline.

`BUILD_TESTING` controls test integration. GoogleTest is first resolved from the system; setting `ARISE_FETCH_GTEST=ON` enables the pinned FetchContent fallback. `ARISE_WARNINGS_AS_ERRORS=ON` is suitable for CI. `ARISE_ENABLE_CLANG_TIDY=ON` activates clang-tidy during C++ compilation when the tool is installed.

CPack produces a compressed archive and a Debian package. The systemd unit uses the final install location for `arised`.
