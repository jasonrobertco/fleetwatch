#pragma once
// A deliberately tiny INI reader for scenario files.
//
//   # comment            (also ';'; a trailing comment needs whitespace before it)
//   [section]            names may contain dots: [fault.bus_off]
//   key = value          values are raw strings, trimmed; no quoting, no continuation
// Duplicate sections are merged in order; a repeated key in one section is an error.
// Errors throw std::runtime_error with the line number.

#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace sil {

struct IniSection {
  std::string name;
  std::vector<std::pair<std::string, std::string>> items;  // file order
};

std::vector<IniSection> parse_ini(std::string_view text);

}  // namespace sil
