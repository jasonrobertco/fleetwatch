"""Generate sil/include/sil/generated/messages.hpp from sil/messages.dbc.

    python scripts/dbc_codegen.py           # rewrite the header
    python scripts/dbc_codegen.py --check   # exit 1 if the header is stale

The DBC is the single source of truth: the C++ simulator packs frames with the
generated code and fleetwatch decodes them with fleetwatch/dbc.py, from the
same file. Standard library only; parsing is fleetwatch.dbc's.

Conventions baked into the generated code (see sil/include/sil/dbc_codec.hpp):
- A signal with scale 1 and offset 0 is an exact integer field (uint64_t, or
  int64_t if signed). Every other signal is a double.
- Packing saturates: a value outside the raw range of the signal's bit width
  is clamped to the nearest representable raw value. NaN packs as raw 0.
  The DBC [min|max] is documentation; it is not enforced.
- A VAL_ table becomes `enum class <Message><Signal>` (CamelCase message name, signal
  name as written) with the table's labels as enumerators; the labels must be valid,
  unique C++ identifiers.
- Rounding is to nearest, ties away from zero.
"""
from __future__ import annotations

import argparse
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from fleetwatch.dbc import Database, Message, Signal, parse_dbc  # noqa: E402

DBC = ROOT / "sil" / "messages.dbc"
HEADER = ROOT / "sil" / "include" / "sil" / "generated" / "messages.hpp"
MAX_PHYS_BITS = 52  # a double holds 53 bits of integer exactly


def camel(name: str) -> str:
    return "".join(p.capitalize() for p in name.split("_"))


def snake(name: str) -> str:
    return re.sub(r"(?<=[a-z0-9])(?=[A-Z])", "_", name).lower()


def is_integer(sig: Signal) -> bool:
    return sig.scale == 1.0 and sig.offset == 0.0


def bits_used(sig: Signal) -> list[int]:
    """Absolute bit numbers (byte * 8 + bit) the signal occupies."""
    if sig.byte_order == "little":
        return list(range(sig.start_bit, sig.start_bit + sig.length))
    out, byte, bit = [], *divmod(sig.start_bit, 8)
    for _ in range(sig.length):
        out.append(byte * 8 + bit)
        byte, bit = (byte + 1, 7) if bit == 0 else (byte, bit - 1)
    return out


def validate(db: Database) -> None:
    ids: set[int] = set()
    for m in db.messages:
        if m.can_id in ids:
            raise ValueError(f"duplicate id 0x{m.can_id:X}")
        ids.add(m.can_id)
        if not 0 < m.dlc <= 8:
            raise ValueError(f"{m.name}: DLC {m.dlc} unsupported (classic CAN, 1..8)")
        used: dict[int, str] = {}
        for s in m.signals:
            if not 1 <= s.length <= 64:
                raise ValueError(f"{m.name}.{s.name}: length {s.length}")
            if not is_integer(s) and s.length > MAX_PHYS_BITS:
                raise ValueError(f"{m.name}.{s.name}: scaled signal wider than {MAX_PHYS_BITS} bits")
            if s.scale == 0.0:
                raise ValueError(f"{m.name}.{s.name}: zero scale")
            for b in bits_used(s):
                if b >= m.dlc * 8:
                    raise ValueError(f"{m.name}.{s.name} does not fit in {m.dlc} bytes")
                if b in used:
                    raise ValueError(f"{m.name}.{s.name} overlaps {used[b]}")
                used[b] = s.name


def cpp_string(s: str) -> str:
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def signal_decl(s: Signal) -> str:
    order = "ByteOrder::Intel" if s.byte_order == "little" else "ByteOrder::Motorola"
    return (f"static constexpr Signal k{s.name}{{{cpp_string(s.name)}, {s.start_bit}, {s.length}, "
            f"{order}, {str(s.signed).lower()}, {s.scale!r}, {s.offset!r}, {cpp_string(s.unit)}}};")


def field_type(s: Signal) -> str:
    if not is_integer(s):
        return "double"
    return "std::int64_t" if s.signed else "std::uint64_t"


def encode_call(s: Signal) -> str:
    f = snake(s.name)
    if not is_integer(s):
        return f"encode_phys(k{s.name}, {f})"
    return f"{'encode_sint' if s.signed else 'encode_uint'}(k{s.name}, {f})"


def decode_call(s: Signal) -> str:
    raw = f"extract_raw(d.data(), kDlc, k{s.name})"
    if not is_integer(s):
        return f"decode_phys(k{s.name}, {raw})"
    return f"{'decode_sint' if s.signed else 'decode_uint'}(k{s.name}, {raw})"


def message_struct(m: Message) -> str:
    cls = camel(m.name)
    out = [f"/// {m.name}, sent by {m.sender}.", f"struct {cls} {{",
           f"  static constexpr std::uint32_t kId = 0x{m.can_id:03X};",
           f"  static constexpr std::size_t kDlc = {m.dlc};", ""]
    out += [f"  {signal_decl(s)}" for s in m.signals]
    names = ", ".join(f"k{s.name}" for s in m.signals)
    out += ["", f"  static constexpr std::array<Signal, {len(m.signals)}> kSignals{{{names}}};", ""]
    for s in m.signals:
        unit = f"  // {s.unit}" if s.unit else ""
        init = "0.0" if field_type(s) == "double" else "0"
        out.append(f"  {field_type(s)} {snake(s.name)} = {init};{unit}")
    out += ["", "  constexpr std::array<std::uint8_t, kDlc> pack() const {",
            "    std::array<std::uint8_t, kDlc> d{};"]
    out += [f"    insert_raw(d.data(), kDlc, k{s.name}, {encode_call(s)});" for s in m.signals]
    out += ["    return d;", "  }", "",
            f"  static constexpr std::optional<{cls}> unpack(std::span<const std::uint8_t> d) {{",
            "    if (d.size() < kDlc) return std::nullopt;", f"    {cls} m;"]
    out += [f"    m.{snake(s.name)} = {decode_call(s)};" for s in m.signals]
    out += ["    return m;", "  }", "};", ""]
    return "\n".join(out)


def enum_decls(db: Database) -> list[str]:
    out = []
    for (can_id, sig_name), table in sorted(db.value_tables.items()):
        msg = db.by_id(can_id)
        sig = next((s for s in msg.signals if s.name == sig_name), None)
        if sig is None:
            raise ValueError(f"VAL_ for unknown signal {msg.name}.{sig_name}")
        labels = list(table.values())
        if len(set(labels)) != len(labels):
            raise ValueError(f"{msg.name}.{sig_name}: duplicate value label")
        for label in labels:
            if not re.fullmatch(r"[A-Za-z_]\w*", label):
                raise ValueError(f"{msg.name}.{sig_name}: label {label!r} is not a C++ identifier")
        for raw in table:
            lo, hi = (-(1 << (sig.length - 1)), (1 << (sig.length - 1)) - 1) if sig.signed \
                else (0, (1 << sig.length) - 1)
            if not lo <= raw <= hi:
                raise ValueError(f"{msg.name}.{sig_name}: value {raw} does not fit the signal")
        base = next(f"std::{'' if sig.signed else 'u'}int{w}_t" for w in (8, 16, 32, 64) if w >= sig.length)
        out += [f"/// Value table of {msg.name}.{sig_name}.", f"enum class {camel(msg.name)}{sig_name} : {base} {{"]
        out += [f"  {label} = {raw}," for raw, label in sorted(table.items())]
        out += ["};", ""]
    return out


def generate(db: Database) -> str:
    validate(db)
    parts = [
        "// GENERATED by scripts/dbc_codegen.py from sil/messages.dbc. Do not edit.",
        "// Regenerate with: python scripts/dbc_codegen.py",
        "#pragma once",
        "",
        "#include <array>",
        "#include <cstddef>",
        "#include <cstdint>",
        "#include <optional>",
        "#include <span>",
        "#include <string_view>",
        "",
        '#include "sil/dbc_codec.hpp"',
        "",
        "namespace sil::dbc {",
        "",
    ]
    parts += enum_decls(db)
    parts += [message_struct(m) for m in db.messages]
    rows = ",\n".join(
        f"    MessageInfo{{{cpp_string(m.name)}, {camel(m.name)}::kId, {camel(m.name)}::kDlc, "
        f"{camel(m.name)}::kSignals}}" for m in db.messages)
    parts += [
        f"inline constexpr std::array<MessageInfo, {len(db.messages)}> kMessages{{{{",
        rows,
        "}};",
        "",
        "constexpr const MessageInfo* find_message(std::uint32_t id) {",
        "  for (const auto& m : kMessages) {",
        "    if (m.id == id) return &m;",
        "  }",
        "  return nullptr;",
        "}",
        "",
        "constexpr const MessageInfo* find_message(std::string_view name) {",
        "  for (const auto& m : kMessages) {",
        "    if (m.name == name) return &m;",
        "  }",
        "  return nullptr;",
        "}",
        "",
        "}  // namespace sil::dbc",
        "",
    ]
    return "\n".join(parts)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--check", action="store_true", help="exit 1 if the header is stale")
    args = ap.parse_args()
    text = generate(parse_dbc(DBC.read_text()))
    if args.check:
        if not HEADER.exists() or HEADER.read_text() != text:
            print(f"{HEADER.relative_to(ROOT)} is stale; run python scripts/dbc_codegen.py")
            return 1
        return 0
    HEADER.parent.mkdir(parents=True, exist_ok=True)
    HEADER.write_text(text)
    print(f"wrote {HEADER.relative_to(ROOT)}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
