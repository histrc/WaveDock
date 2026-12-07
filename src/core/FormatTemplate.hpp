#pragma once

#include <cstddef>
#include <string>
#include <string_view>

namespace wavedock {

/**
 * Safely expands escape sequences (\n, \r, \t, \\) and formats a single
 * numeric placeholder (%[+ -]?(\.[0-9]+)?[fFgGeEdi] or %%) without printf varargs.
 * Returns false with an explanatory error if the template is invalid or overflows max_output_bytes.
 */
bool format_param_template(std::string_view tmpl,
                           double value,
                           std::string& out,
                           std::string& out_error,
                           size_t max_output_bytes = 512);

} // namespace wavedock
