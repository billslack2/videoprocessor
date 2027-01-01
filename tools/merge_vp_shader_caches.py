"""Merge shader caches from trusted, stopped, isolated VP installations.

Run with 64-bit Windows Python. The new output directory contains a seed and
provenance only. No player is launched and no installation is updated.
"""
import argparse
import ctypes as ct
import hashlib
import json
import os
import struct
from contextlib import contextmanager
from pathlib import Path

BIN = Path(__file__).resolve().parents[1] / "3rdparty/libplacebo-beta/bin"
RUNTIME = ("libplacebo-388.dll", "libshaderc_shared.dll", "libspirv-cross-c-shared.dll",
           "libdovi.dll", "liblcms2-2.dll", "libgcc_s_seh-1.dll", "libstdc++-6.dll",
           "libwinpthread-1.dll", "vulkan-1.dll")
CACHE = "VideoProcessorShaderCache.bin"
MAX_OBJECT = 512 * 1024**2
MAX_TOTAL = 4 * 1024**3
MAX_FILE = 5 * 1024**3  # Includes serialized headers and padding.


# API 388 libplacebo/cache.h, including the callback's by-value object.
class CacheParams(ct.Structure):
    _fields_ = [("log", ct.c_void_p), ("max_object_size", ct.c_size_t),
                ("max_total_size", ct.c_size_t), ("set", ct.c_void_p),
                ("get", ct.c_void_p), ("priv", ct.c_void_p)]


class CacheObject(ct.Structure):
    _fields_ = [("key", ct.c_uint64), ("data", ct.c_void_p),
                ("size", ct.c_size_t), ("free", ct.c_void_p)]


Visitor = ct.CFUNCTYPE(None, ct.c_void_p, CacheObject)
Reader = ct.CFUNCTYPE(ct.c_bool, ct.c_void_p, ct.c_size_t, ct.c_void_p)
Writer = ct.CFUNCTYPE(None, ct.c_void_p, ct.c_size_t, ct.c_void_p)


def library():
    if os.name != "nt" or ct.sizeof(ct.c_void_p) != 8:
        raise ValueError("requires x64 Windows Python")
    # Search only the pinned DLL's directory and System32 for dependencies.
    with os.add_dll_directory(str(BIN)):
        lib = ct.CDLL(str(BIN / "libplacebo-388.dll"), winmode=0x100 | 0x800)
    ptr = ct.c_void_p
    for func, result, args in (
        (lib.pl_cache_create, ptr, [ct.POINTER(CacheParams)]),
        (lib.pl_cache_destroy, None, [ct.POINTER(ptr)]),
        (lib.pl_cache_load_ex, ct.c_int, [ptr, Reader, ptr]),
        (lib.pl_cache_save_ex, ct.c_int, [ptr, Writer, ptr]),
        (lib.pl_cache_save, ct.c_size_t, [ptr, ptr, ct.c_size_t]),
        (lib.pl_cache_iterate, None, [ptr, Visitor, ptr]),
    ):
        func.restype, func.argtypes = result, args
    return lib


@contextmanager
def cache(lib):
    params = CacheParams(max_object_size=MAX_OBJECT, max_total_size=MAX_TOTAL)
    handle = ct.c_void_p(lib.pl_cache_create(ct.byref(params)))
    try:
        yield handle
    finally:
        lib.pl_cache_destroy(ct.byref(handle))


def sha(data):
    return hashlib.sha256(data).hexdigest()


def objects(lib, handle):
    entries = {}

    @Visitor
    def visit(_, obj):
        entries[obj.key] = sha((ct.c_ubyte * obj.size).from_address(obj.data))

    lib.pl_cache_iterate(handle, visit, None)
    return entries


def transfer(lib, handle, stream=None, *, reading=False):
    """Stream via libplacebo-owned buffers. Saving to no stream only hashes."""
    digest = hashlib.sha256()
    total = 0
    failure = None
    payload = 0
    remaining = os.fstat(stream.fileno()).st_size if reading else 0

    def chunk(_, size, ptr):
        # ctypes swallows exceptions crossing C callbacks. Propagate them
        # after the library returns, including short reads and disk errors.
        nonlocal total, failure, payload
        if failure is not None:
            return False
        try:
            if not size:
                return True
            if size > MAX_OBJECT or total + size > MAX_FILE:
                raise ValueError("cache exceeds VP's size limits")
            data = (ct.c_ubyte * size).from_address(ptr)
            if stream is not None:
                n = stream.readinto(data) if reading else stream.write(data)
                if n != size:
                    raise ValueError(f"short cache transfer in {stream.name}")
            # API 388 allocates a payload as soon as the 24-byte entry
            # header is returned. Reject oversized declarations beforehand.
            if reading and total and not payload:
                if size != 24:
                    raise ValueError("unexpected cache entry header")
                length = struct.unpack_from("<Q", data, 8)[0]
                payload = (length + 3) & ~3
                if not 0 < length <= MAX_OBJECT or total + size + payload > remaining:
                    raise ValueError("invalid cache entry length")
            elif reading and total:
                if size != payload:
                    raise ValueError("unexpected cache payload size")
                payload = 0
            digest.update(data)
            total += size
            return True
        except Exception as error:
            failure = error
            return False

    if reading:
        count = lib.pl_cache_load_ex(handle, Reader(chunk), None)
    else:
        count = lib.pl_cache_save_ex(handle, Writer(chunk), None)
    if failure is not None:
        raise failure
    return count, total, digest.hexdigest()


def load(lib, handle, path):
    size = path.stat().st_size
    if not 0 < size <= MAX_FILE:
        raise ValueError(f"invalid cache size {path}")
    with path.open("rb") as stream:
        summary = transfer(lib, handle, stream, reading=True)
        if summary[0] <= 0 or summary[1] != size or stream.read(1):
            raise ValueError(f"corrupt or incomplete cache {path}")
    return summary


def inspect_cache(lib, path):
    with cache(lib) as single:
        summary = load(lib, single, path)
        entries = objects(lib, single)
        # A partial load can return a positive count. Require a lossless
        # round trip, including the header, checksum, order and exact length.
        if summary[0] != len(entries) or transfer(lib, single) != summary:
            raise ValueError(f"corrupt, incomplete or incompatible cache {path}")
        return entries, summary


def merge(roots, output):
    output = output.resolve()
    if output.exists() or any((p / "VideoProcessor.exe").exists() or
                              (p / "vprenderer-beta").exists() for p in output.parents):
        raise ValueError("choose a new output directory outside VP installations")
    runtime = {name: sha((BIN / name).read_bytes()) for name in RUNTIME}
    lib = library()
    sources, expected = [], {}
    # Validate one source at a time before allocating the merged cache.
    for root in roots:
        root = root.resolve(strict=True)
        family = root / "vprenderer-beta"
        path = family / CACHE
        if not (root / "VideoProcessor.exe").is_file() or path.with_suffix(".clear").exists():
            raise ValueError(f"invalid installation or pending cache clear in {root}")
        for name, digest in runtime.items():
            if sha((family / name).read_bytes()) != digest:
                raise ValueError(f"runtime mismatch {family / name}")
        entries, (count, size, file_hash) = inspect_cache(lib, path)
        before = len(expected)
        for key, digest in entries.items():
            if expected.setdefault(key, digest) != digest:
                raise ValueError(f"conflicting cache key {key:016x} in {path}")
        sources.append(dict(path=str(path), sha256=file_hash, bytes=size,
                            objects=count, added=len(expected) - before))

    seed = output / CACHE
    pending = output / (CACHE + ".tmp")
    with cache(lib) as union:
        for source in sources:
            path = Path(source["path"])
            if load(lib, union, path) != (source["objects"], source["bytes"], source["sha256"]):
                raise ValueError(f"cache changed or incomplete merge of {path}")
        size = lib.pl_cache_save(union, None, 0)
        if not 0 < size <= MAX_FILE or objects(lib, union) != expected:
            raise ValueError("cache union lost entries or exceeded VP's size limit")
        output.mkdir(parents=True)
        with pending.open("xb") as stream:
            written = transfer(lib, union, stream)

    entries, summary = inspect_cache(lib, pending)
    if entries != expected or summary != written or summary[1] != size:
        raise OSError(f"readback failed for {pending}")
    pending.rename(seed)
    result = dict(path=str(seed), bytes=summary[1], sha256=summary[2], objects=summary[0])
    report = dict(api=388, pinnedBin=str(BIN), runtimeSha256=runtime, sources=sources, seed=result)
    with (output / "manifest.json").open("x", encoding="utf-8") as stream:
        json.dump(report, stream, indent=2)
        stream.write("\n")
    return result


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path, help="new seed directory")
    parser.add_argument("roots", type=Path, nargs="+", help="trusted VP installation roots")
    args = parser.parse_args()
    try:
        print(json.dumps(merge(args.roots, args.output)))
    except (ValueError, OSError) as error:
        parser.error(str(error))
