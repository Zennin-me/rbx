#pragma once
#include <cstddef>
#include "closures.hpp"

struct Reg {
    const char* name;
    LuaCFn fn;
};

extern const Reg kFuncs[];
extern const size_t kFuncCount;
