"""TensorRT-RTX worker setup. Pixel data and streams stay in CUDA."""
import os
from pathlib import Path

# Restrict DLL lookup to the private runtime bundled with this plugin.
with os.add_dll_directory(str(Path(__file__).resolve().parents[1])):
    import tensorrt_rtx as trt

_LOGGER = trt.Logger(trt.ILogger.Severity.ERROR)


def _build(model, width, height, workspace, level):
    builder = trt.Builder(_LOGGER)
    network = builder.create_network(0)
    parser = trt.OnnxParser(network, _LOGGER)
    if not parser.parse(model):
        raise ValueError("ONNX parse failed " + str(parser.get_error(0)))
    if min(width, height) < 16 or width % 16 or height % 16:
        raise ValueError(f"Unsupported network size {width}x{height}")
    for i in range(network.num_inputs):
        tensor = network.get_input(i)
        if tensor.name == "t":
            continue
        shape = list(tensor.shape)
        if len(shape) != 4 or shape[2:] != [-1, -1]:
            raise ValueError(f"Unexpected tensor {tensor.name} {shape}")
        scale = 1 if tensor.name == "img" else 16
        tensor.shape = shape[:2] + [height // scale, width // scale]
    config = builder.create_builder_config()
    config.set_memory_pool_limit(trt.MemoryPoolType.WORKSPACE, workspace)
    config.num_compute_capabilities = 1
    if not config.set_compute_capability(trt.ComputeCapability.CURRENT, 0):
        raise RuntimeError("TensorRT GPU selection failed")
    config.builder_optimization_level = level
    plan = builder.build_serialized_network(network, config)
    if plan is None:
        raise RuntimeError("TensorRT engine build failed")
    return bytes(plan)


def _save(path, data):
    temp = path.with_suffix(path.suffix + f".{os.getpid()}.{id(data)}.tmp")
    try:
        path.parent.mkdir(parents=True, exist_ok=True)
        temp.write_bytes(data)
        temp.replace(path)
    except OSError:
        # A read-only cache must not prevent inference.
        try:
            temp.unlink(missing_ok=True)
        except OSError:
            pass


class Engine:
    def __init__(self, onnx, cache, width, height, workspace, level):
        self.runtime = trt.Runtime(_LOGGER)
        path = Path(cache)
        self.engine = None
        if path.is_file():
            try:
                self.engine = self.runtime.deserialize_cuda_engine(path.read_bytes())
            except (OSError, RuntimeError):
                pass
        if self.engine is None:
            plan = _build(Path(onnx).read_bytes(), width, height, workspace, level)
            self.engine = self.runtime.deserialize_cuda_engine(plan)
            if self.engine is None:
                raise RuntimeError("Cannot load TensorRT engine")
            _save(path, plan)
        config = self.engine.create_runtime_config()
        self.cache = config.create_runtime_cache()
        compiled = Path(cache + ".cache")
        if self.cache is not None:
            if compiled.is_file():
                try:
                    self.cache.deserialize(compiled.read_bytes())
                except (OSError, RuntimeError):
                    pass
            config.set_runtime_cache(self.cache)
        self.context = self.engine.create_execution_context(config)
        if self.context is None:
            raise RuntimeError("Cannot create TensorRT execution context")
        if self.cache is not None and self.cache.has_unserialized_changes():
            data = self.cache.serialize()
            if data is not None:
                _save(compiled, data)

    def shape(self, name):
        dims = tuple(self.engine.get_tensor_shape(name))
        if not dims or min(dims) <= 0:
            raise ValueError("Expected fixed dimensions for " + name)
        return dims

    def size(self, name):
        n = {trt.DataType.FLOAT: 4, trt.DataType.HALF: 2}[self.engine.get_tensor_dtype(name)]
        for dim in self.shape(name):
            n *= dim
        return n

    def names(self):
        return tuple(self.engine.get_tensor_name(i) for i in range(self.engine.num_io_tensors))

    def close(self):
        self.context = self.cache = self.engine = self.runtime = None
