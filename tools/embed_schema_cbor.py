#!/usr/bin/env python3
"""Generate a C++ header embedding the deterministic CBOR `logos.schema_response`
for a CDDL contract document (with optional `--interface ns:root_hex:file.cddl`
entries) and optional 32-byte method/event subtree roots extracted from `.lcnbd`
for `RouteSet::open_route` / narrowed `RouteAccess` (`BC-C10`).
"""

import argparse
import re
from pathlib import Path


COMMITMENT_MODEL_ID = "logos.commitment-model.2026-10"
HASH_PROFILE_ID = "logos.hash-profile.2026-08.choice-index"
HASH_SUITE_ID = "logos.hash-suite.blake3-256"


def encode_head(major: int, n: int) -> bytes:
    mt = major << 5
    if n < 24:
        return bytes([mt | n])
    if n < 0x100:
        return bytes([mt | 24, n])
    if n < 0x10000:
        return bytes([mt | 25]) + n.to_bytes(2, "big")
    if n < 0x100000000:
        return bytes([mt | 26]) + n.to_bytes(4, "big")
    return bytes([mt | 27]) + n.to_bytes(8, "big")


def encode_cbor(v) -> bytes:
    if isinstance(v, str):
        raw = v.encode("utf-8")
        return encode_head(3, len(raw)) + raw
    if isinstance(v, (bytes, bytearray)):
        raw = bytes(v)
        return encode_head(2, len(raw)) + raw
    if isinstance(v, list):
        return encode_head(4, len(v)) + b"".join(encode_cbor(x) for x in v)
    if isinstance(v, dict):
        items = [(encode_cbor(str(k)), encode_cbor(val)) for k, val in v.items()]
        items.sort(key=lambda kv: (len(kv[0]), kv[0]))
        return encode_head(5, len(items)) + b"".join(k + val for k, val in items)
    raise TypeError(f"unsupported type: {type(v)}")


def decode_cbor(data: bytes):
    pos = 0

    def read_u(ai: int) -> int:
        nonlocal pos
        if ai < 24:
            return ai
        if ai == 24:
            v = data[pos]
            pos += 1
            return v
        if ai == 25:
            v = int.from_bytes(data[pos : pos + 2], "big")
            pos += 2
            return v
        if ai == 26:
            v = int.from_bytes(data[pos : pos + 4], "big")
            pos += 4
            return v
        if ai == 27:
            v = int.from_bytes(data[pos : pos + 8], "big")
            pos += 8
            return v
        raise ValueError(f"unsupported CBOR additional info: {ai}")

    def read_val():
        nonlocal pos
        b = data[pos]
        pos += 1
        mt = b >> 5
        ai = b & 0x1F
        if mt == 0:
            return read_u(ai)
        if mt == 1:
            return -1 - read_u(ai)
        if mt == 2:
            n = read_u(ai)
            out = data[pos : pos + n]
            pos += n
            return out
        if mt == 3:
            n = read_u(ai)
            out = data[pos : pos + n].decode("utf-8")
            pos += n
            return out
        if mt == 4:
            n = read_u(ai)
            return [read_val() for _ in range(n)]
        if mt == 5:
            n = read_u(ai)
            out = {}
            for _ in range(n):
                k = read_val()
                v = read_val()
                out[k] = v
            return out
        if mt == 6:
            _tag = read_u(ai)
            return read_val()
        if mt == 7:
            if ai == 20:
                return False
            if ai == 21:
                return True
            if ai == 22:
                return None
            raise ValueError(f"unsupported CBOR simple value: {ai}")
        raise ValueError(f"unsupported CBOR major type: {mt}")

    return read_val()


def sanitize_ident(name: str) -> str:
    return re.sub(r"[^A-Za-z0-9_]", "_", name)


def format_array_32(raw: bytes) -> str:
    if len(raw) != 32:
        raise ValueError(f"expected 32-byte root, got {len(raw)}")
    return ", ".join(f"0x{b:02x}" for b in raw)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("input_cddl", type=Path)
    ap.add_argument("output_hpp", type=Path)
    ap.add_argument("--namespace", required=True)
    ap.add_argument("--symbol", required=True)
    ap.add_argument("--guard", required=True)
    ap.add_argument("--interface", action="append", default=[], help="ns:root_hex:path")
    ap.add_argument("--lcnbd", type=Path, default=None, help="Optional .lcnbd to emit method/event subtree roots")
    ap.add_argument("--roots-prefix", default="", help="Identifier prefix for emitted method/event subtree roots")
    args = ap.parse_args()

    schema_text = args.input_cddl.read_text(encoding="utf-8")
    iface_entries = []
    for spec in args.interface:
        ns, root_hex, path_str = spec.split(":", 2)
        root_bytes = bytes.fromhex(root_hex.strip())
        if len(root_bytes) != 32:
            raise ValueError(f"interface root must be 32 bytes: {root_hex}")
        doc_text = Path(path_str).read_text(encoding="utf-8")
        iface_entries.append((
            ns,
            {
                "commitment": {
                    "commitment_model": COMMITMENT_MODEL_ID,
                    "hash_profile": HASH_PROFILE_ID,
                    "hash_suite": HASH_SUITE_ID,
                    "schema_root": root_bytes,
                },
                "document": doc_text,
                "namespace": ns,
            },
        ))
    iface_entries.sort(key=lambda item: item[0])

    cbor = encode_cbor({
        "schema": schema_text,
        "interface_schemas": [entry for _, entry in iface_entries],
        "supporting_schemas": [],
    })

    lines = [
        f"// Generated by embed_schema_cbor.py from {args.input_cddl.name}. Do not edit.",
        f"#ifndef {args.guard}",
        f"#define {args.guard}",
        "",
        "#include <array>",
        "#include <cstdint>",
        "",
        f"namespace {args.namespace} {{",
        f"inline constexpr std::array<std::uint8_t, {len(cbor)}> {args.symbol}{{{{",
    ]
    for i in range(0, len(cbor), 16):
        chunk = ", ".join(f"0x{b:02x}" for b in cbor[i : i + 16])
        lines.append(f"    {chunk},")
    lines.append("}};")

    if args.lcnbd is not None:
        desc = decode_cbor(args.lcnbd.read_bytes())
        docs = desc.get("documents", [])
        primary = next((d for d in docs if d.get("role") == "primary"), docs[0] if docs else None)
        if primary is None:
            raise ValueError(f"no primary document in {args.lcnbd}")
        prefix = args.roots_prefix
        lines.append("")
        lines.append(f"// Subtree roots extracted from {args.lcnbd.name} for narrowed RouteAccess.")
        for decl in primary.get("declarations", []):
            kind = decl.get("kind")
            name = decl.get("name", "")
            subtree = decl.get("subtree")
            if not isinstance(subtree, (bytes, bytearray)) or len(subtree) != 32:
                continue
            ident = sanitize_ident(name)
            if kind == "method":
                sreq = bool(decl.get("sensitive_request", False))
                sresp = bool(decl.get("sensitive_response", False))
                lines.append(
                    f"inline constexpr std::array<std::uint8_t, 32> k{prefix}MethodRoot_{ident}"
                    f"{{{{{format_array_32(bytes(subtree))}}}}};"
                )
                lines.append(
                    f"inline constexpr bool k{prefix}MethodSensitive_{ident} = "
                    f"{'true' if (sreq or sresp) else 'false'};"
                )
            elif kind == "event":
                lines.append(
                    f"inline constexpr std::array<std::uint8_t, 32> k{prefix}EventRoot_{ident}"
                    f"{{{{{format_array_32(bytes(subtree))}}}}};"
                )

    lines += [
        f"}}  // namespace {args.namespace}",
        "",
        f"#endif  // {args.guard}",
        "",
    ]
    args.output_hpp.parent.mkdir(parents=True, exist_ok=True)
    args.output_hpp.write_text("\n".join(lines), encoding="utf-8")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
