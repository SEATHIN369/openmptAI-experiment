#pragma once

#include <filesystem>
#include <functional>
#include <fstream>
#include <string>
#include <nlohmann/json.hpp>

namespace rop
{
using Json = nlohmann::json;
using StemCheck = std::function<void()>;
using StemProgress = std::function<void(double)>;
using StemLog = std::function<void(const Json &)>;

Json RenderStems(const Json &params, const StemCheck &check, const StemProgress &progress, const StemLog &log);
}
