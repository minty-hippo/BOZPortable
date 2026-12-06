#!/usr/bin/env python3
"""Generate 32-bit Disk:: mirror structs + CopyScalars() helpers via libclang."""

from __future__ import annotations

import argparse
import re
import sys
from dataclasses import dataclass, field
from pathlib import Path

from clang import cindex
from clang.cindex import Cursor, CursorKind, Type, TypeKind


PRIMITIVE_MAP: dict[TypeKind, str] = {
    TypeKind.BOOL: "uint8_t",
    TypeKind.CHAR_S: "char",
    TypeKind.SCHAR: "int8_t",
    TypeKind.CHAR_U: "uint8_t",
    TypeKind.UCHAR: "uint8_t",
    TypeKind.SHORT: "int16_t",
    TypeKind.USHORT: "uint16_t",
    TypeKind.INT: "int32_t",
    TypeKind.UINT: "uint32_t",
    TypeKind.LONG: "int32_t",
    TypeKind.ULONG: "uint32_t",
    TypeKind.LONGLONG: "int64_t",
    TypeKind.ULONGLONG: "uint64_t",
    TypeKind.FLOAT: "float",
    TypeKind.DOUBLE: "double",
    TypeKind.LONGDOUBLE: "double",
}


def sanitize_ident(name: str) -> str:
    cleaned = re.sub(r"[^A-Za-z0-9_]", "_", name)
    return cleaned or "unnamed"


def unwrap_array(t: Type) -> tuple[Type, list[int]]:
    dims: list[int] = []
    cur = t.get_canonical()
    while cur.kind == TypeKind.CONSTANTARRAY:
        dims.append(cur.get_array_size())
        cur = cur.get_array_element_type().get_canonical()
    return cur, dims


def int_type_for_size(size: int, signed: bool = True) -> str:
    prefix = "int" if signed else "uint"
    if size in (1, 2, 4, 8):
        return f"{prefix}{size * 8}_t"
    return f"uint8_t /* size={size} */"


@dataclass
class RecordInfo:
    name: str
    is_union: bool
    size: int
    cursor: Cursor
    value_deps: set[str] = field(default_factory=set)
    ptr_deps: set[str] = field(default_factory=set)


class DiskStructGenerator:
    SIGNED_KINDS = {
        TypeKind.CHAR_S,
        TypeKind.SCHAR,
        TypeKind.SHORT,
        TypeKind.INT,
        TypeKind.LONG,
        TypeKind.LONGLONG,
        TypeKind.ENUM,
    }

    def __init__(self, all_records: dict[str, Cursor]) -> None:
        self.all_records = all_records
        self.selected: dict[str, RecordInfo] = {}

    def select_roots(self, root_names: list[str]) -> None:
        queue = list(root_names)
        visited: set[str] = set()

        while queue:
            name = queue.pop(0)
            if name in visited or name not in self.all_records:
                continue
            visited.add(name)

            cur = self.all_records[name]
            size = cur.type.get_size()
            if size <= 0:
                continue

            info = RecordInfo(
                name=name,
                is_union=(cur.kind == CursorKind.UNION_DECL),
                size=size,
                cursor=cur,
            )
            self._collect_deps(cur, info)
            self.selected[name] = info

            for dep in info.value_deps:
                if dep not in visited:
                    queue.append(dep)

    def _collect_deps(self, record_cursor: Cursor, info: RecordInfo) -> None:
        for child in record_cursor.get_children():
            if child.kind != CursorKind.FIELD_DECL:
                continue
            base_t, _ = unwrap_array(child.type)
            if base_t.kind == TypeKind.POINTER:
                pointee = base_t.get_pointee().get_canonical()
                if pointee.kind == TypeKind.RECORD:
                    decl = pointee.get_declaration()
                    if decl.spelling and not decl.is_anonymous():
                        info.ptr_deps.add(decl.spelling)
            elif base_t.kind == TypeKind.RECORD:
                decl = base_t.get_declaration()
                if decl.is_anonymous() or not decl.spelling:
                    self._collect_deps(decl, info)
                elif decl.spelling in self.all_records:
                    info.value_deps.add(decl.spelling)

    def topo_sort(self) -> list[RecordInfo]:
        order: list[RecordInfo] = []
        state: dict[str, int] = {}

        def visit(name: str) -> None:
            st = state.get(name, 0)
            if st == 2 or name not in self.selected:
                return
            if st == 1:
                return
            state[name] = 1
            for dep in sorted(self.selected[name].value_deps):
                visit(dep)
            state[name] = 2
            order.append(self.selected[name])

        for name in sorted(self.selected.keys()):
            visit(name)
        return order

    def map_type(self, t: Type) -> tuple[str, str]:
        c = t.get_canonical()

        if c.kind == TypeKind.POINTER:
            pointee = c.get_pointee().get_canonical()
            if pointee.kind == TypeKind.CHAR_S or pointee.kind == TypeKind.CHAR_U:
                return "Ptr32<char>", ""
            if pointee.kind == TypeKind.VOID:
                return "Ptr32<void>", ""
            if pointee.kind in PRIMITIVE_MAP:
                return f"Ptr32<{PRIMITIVE_MAP[pointee.kind]}>", ""
            if pointee.kind == TypeKind.RECORD:
                decl = pointee.get_declaration()
                if decl.spelling and decl.spelling in self.selected:
                    return f"Ptr32<{decl.spelling}>", ""
                if decl.spelling:
                    return "Ptr32<void>", f"/* {decl.spelling}* */"
            return "Ptr32<void>", f"/* {t.spelling} */"

        if c.kind in PRIMITIVE_MAP:
            return PRIMITIVE_MAP[c.kind], ""

        if c.kind == TypeKind.ENUM:
            decl = c.get_declaration()
            sz = c.get_size()
            return int_type_for_size(sz, signed=True), f"/* enum {decl.spelling} */"

        if c.kind == TypeKind.RECORD:
            decl = c.get_declaration()
            if decl.spelling in self.selected:
                return decl.spelling, ""
            return f"uint8_t /* unresolved {decl.spelling} */", ""

        sz = c.get_size()
        if sz == 4:
            return "uint32_t", f"/* {t.spelling} */"
        return "uint8_t", f"/* fallback {t.spelling} (size={sz}) */"

    def emit_record_body(
        self,
        record_cursor: Cursor,
        record_size: int,
        is_union: bool,
        indent: str = "    ",
    ) -> tuple[list[str], list[tuple[str, int]]]:
        lines: list[str] = []
        asserts: list[tuple[str, int]] = []
        fields = [c for c in record_cursor.get_children() if c.kind == CursorKind.FIELD_DECL]

        if is_union:
            lines.append(f"{indent}uint8_t _raw[{record_size}];")
            for idx, f in enumerate(fields):
                if f.is_bitfield():
                    lines.append(f"{indent}// bitfield omitted in union: {f.spelling} : {f.get_bitfield_width()}")
                    continue
                fname = sanitize_ident(f.spelling) or f"_u{idx}"
                base_t, dims = unwrap_array(f.type)
                if base_t.kind == TypeKind.RECORD and (base_t.get_declaration().is_anonymous() or not base_t.get_declaration().spelling):
                    sub_decl = base_t.get_declaration()
                    sub_kw = "union" if sub_decl.kind == CursorKind.UNION_DECL else "struct"
                    sub_lines, _ = self.emit_record_body(sub_decl, base_t.get_size(), sub_kw == "union", indent + "    ")
                    lines.append(f"{indent}{sub_kw} {{")
                    lines.extend(sub_lines)
                    dim_str = "".join(f"[{d}]" for d in dims)
                    lines.append(f"{indent}}} {fname}{dim_str};")
                else:
                    cpp_t, comment = self.map_type(base_t)
                    dim_str = "".join(f"[{d}]" for d in dims)
                    suffix = f" {comment}" if comment else ""
                    lines.append(f"{indent}{cpp_t} {fname}{dim_str};{suffix}")
            return lines, asserts

        cursor_byte = 0
        i = 0
        while i < len(fields):
            f = fields[i]
            off_bits = f.get_field_offsetof()
            if off_bits < 0:
                lines.append(f"{indent}// WARNING: unresolved offset for '{f.spelling}'")
                i += 1
                continue

            if f.is_bitfield():
                run_start_byte = off_bits // 8
                if run_start_byte > cursor_byte:
                    pad = run_start_byte - cursor_byte
                    lines.append(f"{indent}uint8_t _pad_0x{cursor_byte:X}[{pad}];")
                    cursor_byte = run_start_byte

                bf_names = []
                max_end_bit = off_bits + f.get_bitfield_width()
                while i < len(fields) and fields[i].is_bitfield():
                    bf = fields[i]
                    bf_off = bf.get_field_offsetof()
                    bf_w = bf.get_bitfield_width()
                    bf_names.append(f"{bf.spelling}:{bf_w}")
                    max_end_bit = max(max_end_bit, bf_off + bf_w)
                    i += 1

                if i < len(fields) and fields[i].get_field_offsetof() >= 0:
                    next_byte = fields[i].get_field_offsetof() // 8
                else:
                    next_byte = (max_end_bit + 7) // 8
                span = max(1, next_byte - cursor_byte)
                lines.append(
                    f"{indent}uint8_t _bitfields_0x{cursor_byte:X}[{span}]; // {', '.join(bf_names)}"
                )
                cursor_byte += span
                continue

            off_byte = off_bits // 8
            if off_byte > cursor_byte:
                pad = off_byte - cursor_byte
                lines.append(f"{indent}uint8_t _pad_0x{cursor_byte:X}[{pad}];")
                cursor_byte = off_byte

            f_size = f.type.get_size()
            base_t, dims = unwrap_array(f.type)
            fname = sanitize_ident(f.spelling) if f.spelling else f"_anon_0x{off_byte:X}"

            if base_t.kind == TypeKind.RECORD and (base_t.get_declaration().is_anonymous() or not base_t.get_declaration().spelling):
                sub_decl = base_t.get_declaration()
                sub_kw = "union" if sub_decl.kind == CursorKind.UNION_DECL else "struct"
                sub_lines, _ = self.emit_record_body(sub_decl, base_t.get_size(), sub_kw == "union", indent + "    ")
                lines.append(f"{indent}{sub_kw} {{")
                lines.extend(sub_lines)
                dim_str = "".join(f"[{d}]" for d in dims)
                lines.append(f"{indent}}} {fname}{dim_str};")
            elif base_t.kind == TypeKind.RECORD and base_t.get_declaration().spelling not in self.selected:
                lines.append(
                    f"{indent}uint8_t {fname}[{f_size}]; // opaque {f.type.spelling}"
                )
            else:
                cpp_t, comment = self.map_type(base_t)
                dim_str = "".join(f"[{d}]" for d in dims)
                suffix = f" {comment}" if comment else ""
                lines.append(f"{indent}{cpp_t} {fname}{dim_str};{suffix}")

            asserts.append((fname, off_byte))
            cursor_byte = off_byte + max(0, f_size)
            i += 1

        if record_size > cursor_byte:
            tail_pad = record_size - cursor_byte
            lines.append(f"{indent}uint8_t _tail_pad_0x{cursor_byte:X}[{tail_pad}];")

        return lines, asserts

    def _emit_copy_field(
        self,
        dst_expr: str,
        src_expr: str,
        base_t: Type,
        dims: list[int],
        indent: str,
        depth: int = 0,
    ) -> list[str]:
        if dims:
            idx = f"i{depth}"
            lines = [f"{indent}for (size_t {idx} = 0; {idx} < {dims[0]}; ++{idx}) {{"]
            lines.extend(
                self._emit_copy_field(
                    f"{dst_expr}[{idx}]",
                    f"{src_expr}[{idx}]",
                    base_t,
                    dims[1:],
                    indent + "    ",
                    depth + 1,
                )
            )
            lines.append(f"{indent}}}")
            return lines

        c = base_t.get_canonical()

        if c.kind == TypeKind.POINTER:
            return [f"{indent}{dst_expr} = nullptr; // Ptr32: resolve in Load_*"]

        if c.kind in PRIMITIVE_MAP or c.kind == TypeKind.ENUM:
            return [
                f"{indent}{dst_expr} = static_cast<std::remove_reference_t<decltype({dst_expr})>>({src_expr});"
            ]

        if c.kind == TypeKind.RECORD:
            decl = c.get_declaration()
            if decl.is_anonymous() or not decl.spelling:
                if decl.kind == CursorKind.UNION_DECL:
                    return [f"{indent}// TODO: copy active member of anonymous union '{dst_expr}'"]
                return self._emit_copy_record_fields(decl, dst_expr, src_expr, indent)

            if decl.spelling in self.selected:
                if self.selected[decl.spelling].is_union:
                    return [f"{indent}// TODO: union {decl.spelling} '{dst_expr}' (copy active member manually)"]
                return [f"{indent}CopyScalars(&({dst_expr}), &({src_expr}));"]

            return [f"{indent}// TODO: opaque external record '{dst_expr}' ({base_t.spelling})"]

        return [f"{indent}// TODO: unsupported field '{dst_expr}' ({base_t.spelling})"]

    def _emit_copy_record_fields(
        self,
        record_cursor: Cursor,
        dst_prefix: str,
        src_prefix: str,
        indent: str = "    ",
    ) -> list[str]:
        lines: list[str] = []
        fields = [c for c in record_cursor.get_children() if c.kind == CursorKind.FIELD_DECL]

        i = 0
        while i < len(fields):
            f = fields[i]
            off_bits = f.get_field_offsetof()
            if off_bits < 0:
                i += 1
                continue

            if f.is_bitfield():
                run_start_byte = off_bits // 8
                bf_arr = f"{src_prefix}._bitfields_0x{run_start_byte:X}"
                while i < len(fields) and fields[i].is_bitfield():
                    bf = fields[i]
                    if bf.spelling:
                        rel_bit = bf.get_field_offsetof() - (run_start_byte * 8)
                        bf_w = bf.get_bitfield_width()
                        bf_kind = bf.type.get_canonical().kind
                        reader = "ReadBitsS32" if bf_kind in self.SIGNED_KINDS else "ReadBitsU32"
                        fname = sanitize_ident(bf.spelling)
                        lines.append(
                            f"{indent}{dst_prefix}.{fname} = "
                            f"static_cast<std::remove_reference_t<decltype({dst_prefix}.{fname})>>("
                            f"{reader}({bf_arr}, {rel_bit}u, {bf_w}u));"
                        )
                    i += 1
                continue

            if not f.spelling:
                base_t, _ = unwrap_array(f.type)
                if base_t.kind == TypeKind.RECORD:
                    decl = base_t.get_declaration()
                    off_byte = off_bits // 8
                    if decl.kind == CursorKind.UNION_DECL:
                        lines.append(f"{indent}// TODO: anonymous union at 0x{off_byte:X} (copy active member manually)")
                    else:
                        lines.extend(
                            self._emit_copy_record_fields(
                                decl,
                                dst_prefix,
                                f"{src_prefix}._anon_0x{off_byte:X}",
                                indent,
                            )
                        )
                i += 1
                continue

            fname = sanitize_ident(f.spelling)
            base_t, dims = unwrap_array(f.type)
            lines.extend(
                self._emit_copy_field(
                    f"{dst_prefix}.{fname}",
                    f"{src_prefix}.{fname}",
                    base_t,
                    dims,
                    indent,
                )
            )
            i += 1

        return lines

    def emit_copy_helpers(self, ordered: list[RecordInfo]) -> list[str]:
        lines: list[str] = [
            "// ============================================================================",
            "// Scalar Copy Helpers (Disk::T -> NativeT)",
            "// ============================================================================",
            "inline uint32_t ReadBitsU32(const uint8_t* bytes, uint32_t bitOffset, uint32_t bitWidth) {",
            "    uint32_t result = 0;",
            "    for (uint32_t b = 0; b < bitWidth; ++b) {",
            "        uint32_t idx = bitOffset + b;",
            "        uint32_t bit = (bytes[idx >> 3] >> (idx & 7u)) & 1u;",
            "        result |= (bit << b);",
            "    }",
            "    return result;",
            "}",
            "",
            "inline int32_t ReadBitsS32(const uint8_t* bytes, uint32_t bitOffset, uint32_t bitWidth) {",
            "    uint32_t u = ReadBitsU32(bytes, bitOffset, bitWidth);",
            "    if (bitWidth > 0 && bitWidth < 32 && (u & (1u << (bitWidth - 1u)))) {",
            "        u |= ~((1u << bitWidth) - 1u);",
            "    }",
            "    return static_cast<int32_t>(u);",
            "}",
            "",
        ]

        for rec in ordered:
            lines.append("template <typename NativeT>")
            lines.append(f"inline void CopyScalars(NativeT* dst, const {rec.name}* src) {{")
            if rec.is_union:
                lines.append("    (void)dst; (void)src;")
                lines.append(f"    // union {rec.name}: copy active member manually based on tag")
            else:
                body = self._emit_copy_record_fields(rec.cursor, "(*dst)", "(*src)")
                if body:
                    lines.extend(body)
                else:
                    lines.append("    (void)dst; (void)src;")
            lines.append("}")
            lines.append("")

        return lines

    def generate_header(self) -> str:
        ordered = self.topo_sort()
        out: list[str] = [
            "// AUTO-GENERATED by tools/gen_disk_structs.py — DO NOT EDIT BY HAND",
            "#pragma once",
            "",
            "#include <cstddef>",
            "#include <cstdint>",
            "#include <type_traits>",
            "",
            "namespace Disk {",
            "",
            "template <typename T>",
            "struct Ptr32 {",
            "    uint32_t raw;",
            "    bool     isNull()      const { return raw == 0; }",
            "    bool     isFollowing() const { return raw == 0xFFFFFFFFu; }",
            "    bool     isInsert()    const { return raw == 0xFFFFFFFEu; }",
            "    uint32_t block()       const { return (raw - 1u) >> 28; }",
            "    uint32_t offset()      const { return (raw - 1u) & 0x0FFFFFFFu; }",
            "};",
            "static_assert(sizeof(Ptr32<void>) == 4, \"Ptr32 must be 4 bytes\");",
            "",
            "// Forward declarations",
        ]

        for rec in ordered:
            kw = "union" if rec.is_union else "struct"
            out.append(f"{kw} {rec.name};")

        out.append("")
        out.append("#pragma pack(push, 1)")
        out.append("")

        for rec in ordered:
            kw = "union" if rec.is_union else "struct"
            body_lines, field_asserts = self.emit_record_body(rec.cursor, rec.size, rec.is_union)
            out.append(f"{kw} {rec.name} {{")
            out.extend(body_lines)
            out.append("};")
            out.append(
                f'static_assert(sizeof({rec.name}) == {rec.size}, '
                f'"Disk::{rec.name} size must match 32-bit retail layout ({rec.size} bytes)");'
            )
            if not rec.is_union:
                for fname, off in field_asserts:
                    out.append(
                        f'static_assert(offsetof({rec.name}, {fname}) == {off}, '
                        f'"Disk::{rec.name}::{fname} offset mismatch");'
                    )
            out.append("")

        out.append("#pragma pack(pop)")
        out.append("")
        out.extend(self.emit_copy_helpers(ordered))
        out.append("} // namespace Disk")
        out.append("")
        return "\n".join(out)


def index_records(tu: cindex.TranslationUnit) -> dict[str, Cursor]:
    records: dict[str, Cursor] = {}

    def walk(cursor: Cursor) -> None:
        if cursor.kind in (CursorKind.STRUCT_DECL, CursorKind.UNION_DECL):
            if cursor.is_definition() and cursor.spelling and not cursor.is_anonymous():
                records[cursor.spelling] = cursor
        for child in cursor.get_children():
            walk(child)

    walk(tu.cursor)
    return records


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Generate 32-bit Disk:: mirror structs from BO1 C++ headers via libclang."
    )
    parser.add_argument("header", type=Path, help="Entry C++ header (e.g. src/database/db_registry.h)")
    parser.add_argument("-o", "--output", type=Path, required=True, help="Output generated header path")
    parser.add_argument(
        "-I", "--include", action="append", default=[], help="Include search paths (repeatable)"
    )
    parser.add_argument(
        "-D", "--define", action="append", default=["BO1_MP", "WIN32"], help="Preprocessor defines"
    )
    parser.add_argument(
        "--roots",
        nargs="+",
        required=True,
        help="Root asset struct names to generate (e.g. RawFile XModel Material GfxWorld)",
    )
    parser.add_argument("--show-diagnostics", action="store_true", help="Print Clang parse diagnostics")
    args = parser.parse_args()

    clang_args = [
        "-x", "c++",
        "-std=c++20",
        "--target=i686-pc-windows-msvc",
        "-fms-extensions",
        "-fms-compatibility",
        "-Wno-everything",
    ]
    for inc in args.include:
        clang_args.append(f"-I{inc}")
    for macro in args.define:
        clang_args.append(f"-D{macro}")

    index = cindex.Index.create()
    tu = index.parse(str(args.header), args=clang_args)

    if args.show_diagnostics:
        for diag in tu.diagnostics:
            if diag.severity >= cindex.Diagnostic.Error:
                print(f"[clang] {diag}", file=sys.stderr)

    all_records = index_records(tu)
    missing = [r for r in args.roots if r not in all_records]
    if missing:
        print(f"Warning: root structs not found in AST: {', '.join(missing)}", file=sys.stderr)

    gen = DiskStructGenerator(all_records)
    gen.select_roots(args.roots)

    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(gen.generate_header(), encoding="utf-8")
    print(f"Generated {len(gen.selected)} Disk:: structs -> {args.output}")
    return 0


if __name__ == "__main__":
    sys.exit(main())