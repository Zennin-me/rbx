// Target profile selector.
// The checked-in/generated profile lives in executor/include/executor_profile.hpp
// and is emitted by offset-dumper (every offset comes from the dump, none are
// hand-maintained). Build with /DNORTHSTAR_PROFILE_FILE="..." to select another.
#pragma once
#ifndef NORTHSTAR_PROFILE_FILE
#define NORTHSTAR_PROFILE_FILE "../../../include/executor_profile.hpp"
#endif
#include NORTHSTAR_PROFILE_FILE
