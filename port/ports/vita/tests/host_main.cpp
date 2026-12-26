#include "port_checks.hpp"
#include <exception>
#include <cstdio>
int main() {
    try {
        return outrun::vita::run_port_checks(stdout).failures ? 1 : 0;
    } catch(const std::exception& error) {
        std::fprintf(stderr,"Unexpected port-check exception: %s\n",error.what());
        return 2;
    }
}
