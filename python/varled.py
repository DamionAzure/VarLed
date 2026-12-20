"""ctypes binding for VarLed. Checks the ABI at attach, before touching the region."""
import ctypes, os

I64, F64, BYTES, STRING = 1, 2, 3, 4

# VL_ERR_* values from varled.h
_ERR = {-1: "MAP", -2: "NOT_FOUND", -3: "EXISTS", -4: "ABI", -5: "FULL", -6: "TYPE",
        -7: "ARENA_FULL", -8: "ARGS", -9: "RANGE", -10: "TORN", -11: "BUFSZ", -12: "KEY", -13: "NAME_CLASH", -14: "BUSY"}

# Layout this binding was written against (must match include/varled.h).
EXPECTED_ABI = 3
EXPECTED_SLOT_SIZE = 64
EXPECTED_OFFSETS = {"seq": 0, "name": 8, "type": 44, "flags": 45, "origin": 46,
                    "len": 48, "head": 52, "inline": 56}


class VarLedError(Exception):
    def __init__(self, code):
        self.code = code
        super().__init__("VarLed error %d (%s)" % (code, _ERR.get(code, "?")))


class VarLedAbiError(VarLedError):
    def __init__(self, msg):
        Exception.__init__(self, "VarLed ABI mismatch: " + msg)
        self.code = -4


class _Info(ctypes.Structure):
    _fields_ = [("name", ctypes.c_char * 36), ("type", ctypes.c_uint8),
                ("flags", ctypes.c_uint8), ("origin", ctypes.c_uint16)]


def _find_lib():
    env = os.environ.get("VARLED_LIB")
    if env:
        return env
    here = os.path.dirname(os.path.abspath(__file__))
    for p in ("../build/libvarled.so", "./libvarled.so", "../build/libvarled.dylib",
              "../build/varled.dll", "../build/Release/varled.dll", "../build/RelWithDebInfo/varled.dll", "./varled.dll", "../build/libvarled.dll", "./libvarled.dll"):
        full = os.path.join(here, p)
        if os.path.exists(full):
            return full
    return "libvarled.so"


def _cname(name):
    """Encode a region or variable name; an embedded NUL would make C silently see a shorter name."""
    b = name.encode("utf-8")
    if b"\x00" in b:
        raise VarLedError(-8)       # VL_ERR_ARGS
    return b


def _check_abi(lib):
    lib.VarLed_AbiVersion.restype = ctypes.c_uint32
    lib.VarLed_SlotSize.restype = ctypes.c_uint32
    lib.VarLed_FieldOffset.restype = ctypes.c_int64
    lib.VarLed_FieldOffset.argtypes = [ctypes.c_char_p]
    if lib.VarLed_AbiVersion() != EXPECTED_ABI:
        raise VarLedAbiError("library ABI %d, binding expects %d" % (lib.VarLed_AbiVersion(), EXPECTED_ABI))
    if lib.VarLed_SlotSize() != EXPECTED_SLOT_SIZE:
        raise VarLedAbiError("slot size %d, binding expects %d" % (lib.VarLed_SlotSize(), EXPECTED_SLOT_SIZE))
    for field, want in EXPECTED_OFFSETS.items():
        got = lib.VarLed_FieldOffset(field.encode())
        if got != want:
            raise VarLedAbiError("field %r at offset %d, binding expects %d" % (field, got, want))


def _bind(lib):
    vp, u16, u64 = ctypes.c_void_p, ctypes.c_uint16, ctypes.c_uint64
    sig = {
        "VarLed_Create": ([ctypes.c_char_p, u64, ctypes.POINTER(vp)], ctypes.c_int),
        "VarLed_Attach": ([ctypes.c_char_p, ctypes.POINTER(vp)], ctypes.c_int),
        "VarLed_CreateKeyed": ([ctypes.c_char_p, u64, ctypes.c_char_p, ctypes.POINTER(vp)], ctypes.c_int),
        "VarLed_AttachKeyed": ([ctypes.c_char_p, ctypes.c_char_p, ctypes.POINTER(vp)], ctypes.c_int),
        "VarLed_CreateOrAttachKeyed": ([ctypes.c_char_p, u64, ctypes.c_char_p, ctypes.POINTER(vp)], ctypes.c_int),
        "VarLed_SetIdleTimeout": ([vp, ctypes.c_uint32], ctypes.c_int),
        "VarLed_CreateOrAttach": ([ctypes.c_char_p, u64, ctypes.POINTER(vp)], ctypes.c_int),
        "VarLed_ReclaimLeaks": ([vp, ctypes.POINTER(u64)], ctypes.c_int),
        "VarLed_Detach": ([vp], None),
        "VarLed_Register": ([vp, ctypes.c_char_p, ctypes.c_int, ctypes.POINTER(u16)], ctypes.c_int),
        "VarLed_SetI64": ([vp, u16, ctypes.c_int64], ctypes.c_int),
        "VarLed_GetI64": ([vp, u16, ctypes.POINTER(ctypes.c_int64)], ctypes.c_int),
        "VarLed_SetF64": ([vp, u16, ctypes.c_double], ctypes.c_int),
        "VarLed_GetF64": ([vp, u16, ctypes.POINTER(ctypes.c_double)], ctypes.c_int),
        "VarLed_SetBytes": ([vp, u16, ctypes.c_char_p, u64], ctypes.c_int),
        "VarLed_GetBytes": ([vp, u16, ctypes.c_char_p, u64, ctypes.POINTER(u64)], ctypes.c_int),
        "VarLed_GetInfo": ([vp, u16, ctypes.POINTER(_Info)], ctypes.c_int),
    }
    for name, (args, res) in sig.items():
        fn = getattr(lib, name)
        fn.argtypes, fn.restype = args, res


def _ck(rc):
    if rc != 0:
        raise VarLedError(rc)


class VarLed:
    def __init__(self, lib, handle):
        self._lib, self._h = lib, handle
        self._types = {}

    @classmethod
    def _open(cls, fn_name, name, extra, lib):
        lib = ctypes.CDLL(lib or _find_lib())
        _check_abi(lib)          # before any region access
        _bind(lib)
        h = ctypes.c_void_p()
        _ck(getattr(lib, fn_name)(_cname(name), *extra, ctypes.byref(h)))
        return cls(lib, h)

    @classmethod
    def create(cls, name, arena_max=0, lib=None, key=None):
        if key is None: return cls._open("VarLed_Create", name, (arena_max,), lib)
        return cls._open("VarLed_CreateKeyed", name, (arena_max, key.encode()), lib)

    @classmethod
    def create_or_attach(cls, name, arena_max=0, lib=None, key=None):
        if key is None: return cls._open("VarLed_CreateOrAttach", name, (arena_max,), lib)
        return cls._open("VarLed_CreateOrAttachKeyed", name, (arena_max, key.encode()), lib)

    @classmethod
    def attach(cls, name, lib=None, key=None):
        if key is None: return cls._open("VarLed_Attach", name, (), lib)
        return cls._open("VarLed_AttachKeyed", name, (key.encode(),), lib)

    def set_idle_timeout(self, ms):
        """Free the region `ms` after the last attacher is gone (0 = never)."""
        _ck(self._lib.VarLed_SetIdleTimeout(self._h, ms))

    def reclaim_leaks(self):
        """Give back arena chunks leaked by killed writers; returns the chunk count.
        Raises VarLedError(-14, BUSY) unless this is the only live attacher."""
        n = ctypes.c_uint64()
        _ck(self._lib.VarLed_ReclaimLeaks(self._h, ctypes.byref(n)))
        return n.value

    def register(self, name, type_):
        a = ctypes.c_uint16()
        _ck(self._lib.VarLed_Register(self._h, _cname(name), type_, ctypes.byref(a)))
        self._types[a.value] = type_
        return a.value

    def _type(self, addr):
        t = self._types.get(addr)
        if t is None:
            info = _Info()
            _ck(self._lib.VarLed_GetInfo(self._h, addr, ctypes.byref(info)))
            t = self._types[addr] = info.type
        return t

    def set(self, addr, value):
        t, L = self._type(addr), self._lib
        if t == I64:
            _ck(L.VarLed_SetI64(self._h, addr, int(value)))
        elif t == F64:
            _ck(L.VarLed_SetF64(self._h, addr, float(value)))
        elif t in (BYTES, STRING):
            if t == STRING:
                if not isinstance(value, str):
                    raise VarLedError(-6)
                value = value.encode("utf-8", "surrogateescape")
            elif not isinstance(value, (bytes, bytearray)):
                raise VarLedError(-6)
            _ck(L.VarLed_SetBytes(self._h, addr, bytes(value), len(value)))

    def get(self, addr):
        t, L = self._type(addr), self._lib
        if t == I64:
            x = ctypes.c_int64(); _ck(L.VarLed_GetI64(self._h, addr, ctypes.byref(x))); return x.value
        if t == F64:
            x = ctypes.c_double(); _ck(L.VarLed_GetF64(self._h, addr, ctypes.byref(x))); return x.value
        n, cap = ctypes.c_uint64(), 256
        while True:
            buf = ctypes.create_string_buffer(cap)
            rc = L.VarLed_GetBytes(self._h, addr, buf, cap, ctypes.byref(n))
            if rc == -11:
                cap = n.value + 1
                continue
            _ck(rc)
            data = buf.raw[:n.value]
            return data.decode("utf-8", "surrogateescape") if t == STRING else data

    def close(self):
        if self._h:
            self._lib.VarLed_Detach(self._h)
            self._h = None
