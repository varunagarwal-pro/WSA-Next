#!/usr/bin/env python3
# WSA-Next (c) 2027 Marek Wesołowski - wesmar
#
# Microsoft's libEGL_emulation.so (WSA 2407), the EGL driver on the vendor disk.
#
# The driver keeps the syncs of an app in one std::unordered_map, gSyncMap. eglCreateSyncKHR adds to
# it, eglDestroySyncKHR takes out of it and four more functions search it, all without a lock. EGL
# allows these calls from several threads at once, and Firefox makes them so for WebGL: one thread
# then follows a bucket which another one is just moving or freeing, and the app ends with SIGSEGV.
#
# The patch puts one mutex around every use of the map. Each of the six functions had its own copy of
# the search. They now call one search, which holds the mutex and takes its reference to the sync
# before it lets go, and the room of the old copies holds the new code. Waiting for a sync and every
# call to the host stay outside the mutex. The mutex lies behind .bss: the segment grows by a few
# bytes in memory, within its last page, and is zero there, which is PTHREAD_MUTEX_INITIALIZER.
#
# The code is in asm/egl-sync-{x64,x86,arm64}.S.
#
# Usage: python3 -I patch-libegl.py <libEGL_emulation.so>
#        python3 -I patch-libegl.py --patched     prints the digests of the patched files

import hashlib
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parent))  # python3 -I leaves it out
import asmpatch  # noqa: E402

# SHA-256 of Microsoft's file: (source, clang target, size in memory of .data and .bss, SHA-256 after)
LIBRARIES = {
    "1609d44b6dc87890708844c00c2461dd9d8ba1ae2ff9ee1337a7eed29bdf27b5":
        ("egl-sync-x64.S", "x86_64", 0x571,
         "877bcb99bc36a3b88bab87e9686d44092d27cefc68e7ceb8c43f675f8115edb1"),
    "cf432b384411f3847fa5e6777eb6942491697e2d3c677cfc8e7204c959af3095":
        ("egl-sync-x86.S", "i686", 0x2AD,
         "d636df8caa0edfadcd0e930bd29a20863648c60390135effb57d5a2c210d9248"),
    "2f9dea5bf9b2bdf80fb6facbf1231f9fe93cdc428646e4c817424ed776f2187e":
        ("egl-sync-arm64.S", "aarch64", 0x56D,
         "7c5982cdb03589ecad34180550884ccf76c091392a84267be340cf76fff61f9e"),
}


def load_segments(data):
    """[(offset of the header, file offset, address, size in the file, size in memory, flags)]"""
    wide = data[4] == 2
    table, = struct.unpack_from("<Q" if wide else "<I", data, 0x20 if wide else 0x1C)
    size, count = struct.unpack_from("<HH", data, 0x36 if wide else 0x2A)
    found = []
    for at in range(table, table + size * count, size):
        if wide:
            kind, flags, off, va, _, filesz, memsz, _ = struct.unpack_from("<IIQQQQQQ", data, at)
        else:
            kind, off, va, _, filesz, memsz, flags, _ = struct.unpack_from("<8I", data, at)
        if kind == 1:
            found.append((at, off, va, filesz, memsz, flags))
    return found


def assemble(original, source, target, memory):
    patched = bytearray(original)
    segments = load_segments(original)
    header, _, _, _, size, flags = segments[-1]
    memsz = header + (0x28 if original[4] == 2 else 0x14)
    if (size, flags) != (memory, 6):
        raise ValueError("unexpected last LOAD segment")
    (first, _), *_ = code = asmpatch.assemble(source, target)
    if first != memsz:
        raise ValueError(f"the source does not grow the segment at {memsz:#x}")
    for va, new in code:
        where = [off + va - start for _, off, start, filesz, _, flags in segments
                 if flags == (4 if va == first else 5) and start <= va and va + len(new) <= start + filesz]
        if len(where) != 1:
            raise ValueError(f"{va:#x}: not in the file")
        patched[where[0]:where[0] + len(new)] = new
    return bytes(patched)


def patch(path):
    original = path.read_bytes()
    digest = hashlib.sha256(original).hexdigest()
    if digest in (known[3] for known in LIBRARIES.values()):
        print(f"{path.name}: already patched")
        return
    if digest not in LIBRARIES:
        raise ValueError(f"{path}: unknown WSA 2407 input ({digest})")
    source, target, memory, expected = LIBRARIES[digest]
    result = assemble(original, source, target, memory)
    if (digest := hashlib.sha256(result).hexdigest()) != expected:
        raise ValueError(f"unexpected patched SHA-256: {digest}")
    path.write_bytes(result)
    print(f"{path.name}: one lock for the syncs, {target} ({digest})")


def main():
    if len(sys.argv) != 2:
        print(f"Usage: {Path(sys.argv[0]).name} <libEGL_emulation.so> | --patched", file=sys.stderr)
        return 2
    if sys.argv[1] == "--patched":
        for _, target, _, digest in LIBRARIES.values():
            print(target, digest)
        return 0
    try:
        patch(Path(sys.argv[1]))
    except (OSError, ValueError, struct.error) as error:
        print(f"libEGL_emulation: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
