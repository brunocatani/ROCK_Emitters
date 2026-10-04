"""Read a version-1 x64 Emitters snapshot without a debugger or live process.

Usage: python inspect_crash_snapshot.py <capture.snapshot>
Prints JSON. Stack entries are address candidates, not an unwound call stack.
The snapshot is saved before MiniDumpWriteDump and survives a writer failure.
"""
import json
from pathlib import Path
import struct
import sys


def inspect(path):
    data = Path(path).read_bytes()
    magic, version, shared_size, page_count, module_count, module_error, complete = struct.unpack_from("<8s6I", data)
    if magic != b"ROCKSNAP" or version != 1 or shared_size != 1488 or complete != 1:
        raise ValueError("Incomplete or unsupported snapshot")
    if page_count > 256 or module_count > 512 or len(data) != 32 + shared_size + page_count * 4112 + module_count * 536:
        raise ValueError("Invalid snapshot lengths")
    shared = memoryview(data)[32:32 + shared_size]
    exception_code = struct.unpack_from("<I", shared, 104)[0]
    exception_address = struct.unpack_from("<Q", shared, 120)[0]
    operation, target = struct.unpack_from("<QQ", shared, 136)
    registers = {name: struct.unpack_from("<Q", shared, 256 + offset)[0]
                 for name, offset in {"rax": 0x78, "rcx": 0x80, "rdx": 0x88, "rbx": 0x90,
                     "rsp": 0x98, "rbp": 0xA0, "rsi": 0xA8, "rdi": 0xB0,
                     "r8": 0xB8, "r9": 0xC0, "r10": 0xC8, "r11": 0xD0,
                     "r12": 0xD8, "r13": 0xE0, "r14": 0xE8, "r15": 0xF0, "rip": 0xF8}.items()}
    pages = []
    cursor = 32 + shared_size
    for _ in range(page_count):
        address, size, error = struct.unpack_from("<QII", data, cursor)
        if size > 4096:
            raise ValueError("Invalid page size")
        pages.append((address, data[cursor + 16:cursor + 16 + size], error))
        cursor += 4112
    modules = []
    for _ in range(module_count):
        base, size = struct.unpack_from("<QI", data, cursor)
        name = data[cursor + 16:cursor + 536].decode("utf-16le").split("\0", 1)[0]
        modules.append({"base": base, "size": size, "path": name})
        cursor += 536

    def symbolize(address):
        for module in modules:
            if module["base"] <= address < module["base"] + module["size"]:
                return f'{module["path"]}+0x{address-module["base"]:X}'
        return None

    stack = []
    for address, payload, error in pages:
        begin = max(0, registers["rsp"] - address)
        end = min(len(payload), registers["rsp"] + 4096 - address)
        for offset in range(begin, end - 7, 8):
            value = struct.unpack_from("<Q", payload, offset)[0]
            symbol = symbolize(value)
            if symbol:
                stack.append({"stack_address": hex(address + offset), "value": hex(value), "module_address": symbol})
    return {"process_id": struct.unpack_from("<I", shared, 4)[0],
            "thread_id": struct.unpack_from("<I", shared, 8)[0],
            "exception": {"code": hex(exception_code), "address": hex(exception_address),
                          "module_address": symbolize(exception_address), "operation": operation, "target": hex(target)},
            "registers": {name: hex(value) for name, value in registers.items()},
            "weapon_generation": struct.unpack_from("<Q", shared, 72)[0],
            "previous_weapon_generation": struct.unpack_from("<Q", shared, 80)[0],
            "render_activity": struct.unpack_from("<i", shared, 64)[0],
            "pages": [{"address": hex(address), "bytes": len(payload), "error": error} for address, payload, error in pages],
            "module_error": module_error,
            "modules": [{**module, "base": hex(module["base"])} for module in modules],
            "stack_address_candidates_not_unwound": sorted(stack, key=lambda entry: int(entry["stack_address"], 16))}


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit(__doc__)
    print(json.dumps(inspect(sys.argv[1]), indent=2))
