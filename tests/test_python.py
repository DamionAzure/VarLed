import os, shutil, subprocess, sys, tempfile
sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "python"))
import pytest
import varled

HELPER = os.environ["VL_HELPER"]
REGION = "vlpy%d" % os.getpid()

def helper(*a):
    return subprocess.run([HELPER, *a]).returncode

@pytest.fixture(autouse=True)
def cleanup():
    yield
    helper("destroy", REGION)

def test_c_writes_python_reads():
    assert helper("put", REGION) == 0
    v = varled.VarLed.attach(REGION)
    assert v.get(v.register("c_i", varled.I64)) == -1234567890123
    assert v.get(v.register("c_f", varled.F64)) == 3.25
    assert v.get(v.register("c_s", varled.STRING)) == "héllo"
    v.close()

def test_python_writes_c_reads():
    assert helper("put", REGION) == 0
    v = varled.VarLed.attach(REGION)
    v.set(v.register("py_i", varled.I64), 99)
    v.set(v.register("py_f", varled.F64), -0.5)
    v.set(v.register("py_s", varled.STRING), "pyü")
    v.set(v.register("py_b", varled.BYTES), b"\x00\xff\x01")
    v.close()
    assert helper("check", REGION) == 0

def test_create_and_roundtrip_large_string():
    v = varled.VarLed.create(REGION, 8 << 20)
    a = v.register("big", varled.STRING)
    s = "x" * 100000
    v.set(a, s)
    assert v.get(a) == s
    with pytest.raises(varled.VarLedError):
        v.set(a, 12345)          # wrong type for a string variable
    v.close()

@pytest.mark.skipif(shutil.which("gcc") is None, reason="needs gcc to build a stub library")
def test_abi_error():
    d = tempfile.mkdtemp()
    src = os.path.join(d, "stub.c"); lib = os.path.join(d, "libstub.so")
    open(src, "w").write(
        "#include <stdint.h>\n#include <string.h>\n"
        "uint32_t VarLed_AbiVersion(void){return 1;}\n"
        "uint32_t VarLed_SlotSize(void){return 128;}\n"
        "int64_t VarLed_FieldOffset(const char*f){return 0;}\n")
    subprocess.check_call(["gcc", "-shared", "-fPIC", src, "-o", lib])
    with pytest.raises(varled.VarLedAbiError):
        varled.VarLed.attach(REGION, lib=lib)


def test_create_or_attach():
    a = varled.VarLed.create_or_attach(REGION)
    a.set(a.register("k", varled.I64), 5)
    b = varled.VarLed.create_or_attach(REGION)      # leftover region: attaches, keeps data
    assert b.get(b.register("k", varled.I64)) == 5
    a.close(); b.close()


def test_key_and_idle_timeout():
    a = varled.VarLed.create_or_attach(REGION, key="k1")
    with pytest.raises(Exception):
        varled.VarLed.attach(REGION)                 # no key -> VL_ERR_KEY
    with pytest.raises(Exception):
        varled.VarLed.attach(REGION, key="nope")
    b = varled.VarLed.attach(REGION, key="k1")
    b.set_idle_timeout(0)
    a.close(); b.close()


def test_names_with_nul_are_rejected():
    v = varled.VarLed.create_or_attach(REGION)
    with pytest.raises(Exception):
        v.register("abc\x00def", varled.I64)        # C would silently see "abc"
    with pytest.raises(Exception):
        varled.VarLed.create_or_attach("reg\x00ion")
    v.close()
