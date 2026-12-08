"""Read a PyTorch .pt checkpoint (zip + pickle) WITHOUT PyTorch: returns {name: (shape, flat list of floats)}.

Used for the RL walking policy (policy/model_*.pt). Float32 / float64 / int64 / int32 / bool tensors. Run on its own to list every tensor:
    python3 tools/read_checkpoint.py policy/model_999.pt
"""
import pickle
import struct
import sys
import zipfile


_FORMATS = {"Float": "f", "Double": "d", "Long": "q", "Int": "i", "Bool": "?"}


class _Storage:
    def __init__(self, key, dtype):
        self.key, self.dtype = key, dtype


class _Tensor:
    def __init__(self, storage, offset, shape, stride):
        self.storage, self.offset, self.shape, self.stride = storage, offset, tuple(shape), tuple(stride)


def _rebuild_tensor(storage, offset, shape, stride, *rest):
    return _Tensor(storage, offset, shape, stride)


class _Unpickler(pickle.Unpickler):
    def find_class(self, module, name):
        if module == "torch._utils" and name in ("_rebuild_tensor_v2", "_rebuild_tensor"):
            return _rebuild_tensor
        if module == "torch" and name.endswith("Storage"):
            return name                                  # dtype marker, e.g. "FloatStorage"
        if module == "collections" and name == "OrderedDict":
            import collections
            return collections.OrderedDict
        if module == "torch" and name == "device":
            return lambda *a: "device"
        if module.startswith("torch") or module.startswith("numpy"):
            return lambda *a, **k: f"<{module}.{name}>"  # anything else: keep a marker, don't execute
        raise pickle.UnpicklingError(f"refusing {module}.{name}")

    def persistent_load(self, pid):
        # ('storage', storage_type, key, location, numel)
        _, stype, key, _, _ = pid
        dtype = stype if isinstance(stype, str) else str(stype)
        return _Storage(key, dtype)


def load(path):
    z = zipfile.ZipFile(path)
    names = z.namelist()
    root = names[0].split("/")[0]
    obj = _Unpickler(z.open(f"{root}/data.pkl")).load()
    cache = {}

    def values(t):
        if t.storage.key not in cache:
            fmt = next((f for k, f in _FORMATS.items() if t.storage.dtype.startswith(k)), None)
            if fmt is None:
                raise ValueError(f"unsupported tensor type {t.storage.dtype}")
            raw = z.read(f"{root}/data/{t.storage.key}")
            size = struct.calcsize(fmt)
            cache[t.storage.key] = struct.unpack(f"<{len(raw) // size}{fmt}", raw)
        data = cache[t.storage.key]
        n = 1
        for s in t.shape:
            n *= s
        # contiguous row-major expected (rsl_rl weights are); check the strides
        exp, acc = [], 1
        for s in reversed(t.shape):
            exp.insert(0, acc); acc *= s
        if t.shape and tuple(exp) != t.stride:
            raise ValueError(f"non-contiguous tensor {t.shape} {t.stride}")
        return list(data[t.offset:t.offset + n])

    out = {}

    def walk(o, prefix):
        if isinstance(o, _Tensor):
            out[prefix] = (o.shape, values(o))
        elif isinstance(o, dict):
            for k, v in o.items():
                walk(v, f"{prefix}.{k}" if prefix else str(k))
        elif isinstance(o, (list, tuple)):
            for i, v in enumerate(o):
                walk(v, f"{prefix}[{i}]")
        else:
            out.setdefault("_meta", {})[prefix] = o
    walk(obj, "")
    return out


if __name__ == "__main__":
    ck = load(sys.argv[1])
    for k, v in ck.items():
        if k == "_meta":
            for mk, mv in v.items():
                print(f"meta {mk} = {str(mv)[:100]}")
        else:
            print(f"{k:60s} {v[0]}")
