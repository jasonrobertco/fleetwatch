#include "sil/ini.hpp"

#include <algorithm>
#include <stdexcept>

namespace sil {

namespace {
std::string trim(std::string_view s) {
  const auto ws = [](char c) { return c == ' ' || c == '\t' || c == '\r'; };
  while (!s.empty() && ws(s.front())) s.remove_prefix(1);
  while (!s.empty() && ws(s.back())) s.remove_suffix(1);
  return std::string(s);
}

[[noreturn]] void fail(std::size_t line, const std::string& what) {
  throw std::runtime_error("ini line " + std::to_string(line) + ": " + what);
}
}  // namespace

std::vector<IniSection> parse_ini(std::string_view text) {
  std::vector<IniSection> sections;
  IniSection* cur = nullptr;
  std::size_t line_no = 0;
  std::size_t pos = 0;
  while (pos <= text.size()) {
    const std::size_t nl = text.find('\n', pos);
    std::string_view raw = text.substr(pos, nl == std::string_view::npos ? text.size() - pos : nl - pos);
    pos = nl == std::string_view::npos ? text.size() + 1 : nl + 1;
    ++line_no;

    // Strip a comment: at the start of the (trimmed) line or after whitespace.
    for (std::size_t i = 0; i < raw.size(); ++i) {
      if ((raw[i] == '#' || raw[i] == ';') && (i == 0 || raw[i - 1] == ' ' || raw[i - 1] == '\t')) {
        raw = raw.substr(0, i);
        break;
      }
    }
    const std::string line = trim(raw);
    if (line.empty()) continue;

    if (line.front() == '[') {
      if (line.back() != ']') fail(line_no, "unterminated section header");
      const std::string name = trim(std::string_view(line).substr(1, line.size() - 2));
      if (name.empty()) fail(line_no, "empty section name");
      auto it = std::find_if(sections.begin(), sections.end(),
                             [&](const IniSection& s) { return s.name == name; });
      if (it == sections.end()) {
        sections.push_back(IniSection{name, {}});
        it = sections.end() - 1;
      }
      cur = &*it;
      continue;
    }
    const std::size_t eq = line.find('=');
    if (eq == std::string::npos) fail(line_no, "expected key = value");
    if (cur == nullptr) fail(line_no, "key outside any section");
    const std::string key = trim(std::string_view(line).substr(0, eq));
    const std::string value = trim(std::string_view(line).substr(eq + 1));
    if (key.empty()) fail(line_no, "empty key");
    for (const auto& kv : cur->items) {
      if (kv.first == key) fail(line_no, "duplicate key '" + key + "'");
    }
    cur->items.emplace_back(key, value);
  }
  return sections;
}

}  // namespace sil
