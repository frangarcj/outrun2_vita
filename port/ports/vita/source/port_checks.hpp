#pragma once
#include <cstdio>
namespace outrun::vita {
struct CheckResult { unsigned checks{}, failures{}; };
CheckResult run_port_checks(std::FILE* log);
}
