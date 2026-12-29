#pragma once
#include <filesystem>

namespace iris::portable {
struct Plan;
int activate(const std::filesystem::path& stage, const Plan& plan);
int runUpdate(const std::filesystem::path& self);
}
