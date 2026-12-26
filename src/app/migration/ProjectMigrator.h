#pragma once

#include <filesystem>
#include <functional>
#include <optional>
#include <vector>
#include <nlohmann/json.hpp>

namespace bz::app::migration {

/// No destination means read-only analysis. A destination must be new.
nlohmann::json Run(const std::filesystem::path& project, const std::optional<std::filesystem::path>& destination,
                   const std::function<bool()>& cancelled = {},
                   const nlohmann::json* reviewedFiles = nullptr);

int Command(const std::vector<std::filesystem::path>& args);

} // namespace bz::app::migration
