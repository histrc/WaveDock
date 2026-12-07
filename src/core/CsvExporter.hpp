#pragma once

#include "core/TimeSeriesStore.hpp"

#include <filesystem>
#include <string>

namespace wavedock {

/**
 * Atomically exports a StoreSnapshot into a UTF-8 CSV file using a temp file + replace,
 * escaping spreadsheet formula prefixes on channel headers.
 */
bool export_csv(const std::filesystem::path& filepath,
                const StoreSnapshot& snapshot,
                std::string* out_error = nullptr);

bool export_csv(const std::filesystem::path& filepath,
                const TimeSeriesStore& store,
                std::string* out_error = nullptr);

bool export_csv(const std::string& filepath_utf8,
                const TimeSeriesStore& store,
                std::string* out_error = nullptr);

} // namespace wavedock
