/* Placeholder for a target whose sources are still C++. The pure-C build
 * (MEP_CXX=OFF, cmake/pure_c.cmake) declares such targets with this file so
 * CMakeLists.txt configures unchanged; they are EXCLUDE_FROM_ALL and are not
 * meant to be built. Build with -DMEP_CXX=ON to get the real target. */
#include <stdio.h>

int main(void) {
    fputs("this target is C++ and is not part of the pure-C build (configure with -DMEP_CXX=ON)\n", stderr);
    return 1;
}
