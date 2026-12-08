import java.lang.foreign.AddressLayout;
import java.lang.foreign.Arena;
import java.lang.foreign.FunctionDescriptor;
import java.lang.foreign.Linker;
import java.lang.foreign.MemorySegment;
import java.lang.foreign.SymbolLookup;
import java.lang.foreign.ValueLayout;
import java.lang.invoke.MethodHandle;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;

/**
 * VarLed from Java with only the JDK (java.lang.foreign): no Maven, no JNA.
 * JDK 21 needs --enable-preview; JDK 22+ does not.
 *
 *   java --enable-preview --source 21 --enable-native-access=ALL-UNNAMED VarLedFfm.java publish demo1
 *   java --enable-preview --source 21 --enable-native-access=ALL-UNNAMED VarLedFfm.java read demo1
 *   java --enable-preview --source 21 --enable-native-access=ALL-UNNAMED VarLedFfm.java destroy demo1
 *
 * Library: -Dvarled.lib=/full/path/to/libvarled.so (or varled.dll), or env VARLED_LIB.
 */
public final class VarLedFfm {
    static final int VL_I64 = 1, VL_F64 = 2, VL_STRING = 4;
    static final Linker LINKER = Linker.nativeLinker();
    static SymbolLookup lib;

    static MethodHandle fn(String name, FunctionDescriptor d) {
        return LINKER.downcallHandle(lib.find(name).orElseThrow(() -> new IllegalStateException("missing symbol " + name)), d);
    }
    static final ValueLayout.OfInt I = ValueLayout.JAVA_INT;
    static final ValueLayout.OfLong J = ValueLayout.JAVA_LONG;
    static final ValueLayout.OfShort S = ValueLayout.JAVA_SHORT;
    static final ValueLayout.OfDouble D = ValueLayout.JAVA_DOUBLE;
    static final AddressLayout A = ValueLayout.ADDRESS;

    static MethodHandle create, attach, detach, destroy, register, lookup, setI64, getI64, setF64, getF64, setBytes, getBytes;

    static void init(Arena arena) {
        String p = System.getProperty("varled.lib", System.getenv("VARLED_LIB"));
        if (p == null) {
            for (String c : new String[]{"../../VarLed/build/libvarled.so", "../../VarLed/build/varled.dll",
                    "../../VarLed/build/libvarled.dll", "../../VarLed/build/libvarled.dylib",
                    "../../build/libvarled.so", "../../build/varled.dll", "../../build/Release/varled.dll"})
                if (Files.exists(Path.of(c))) { p = c; break; }
        }
        if (p == null) throw new IllegalStateException("set -Dvarled.lib=/path/to/libvarled.so (or varled.dll)");
        lib = SymbolLookup.libraryLookup(Path.of(p).toAbsolutePath(), arena);
        create   = fn("VarLed_CreateOrAttach",   FunctionDescriptor.of(I, A, J, A));
        attach   = fn("VarLed_Attach",   FunctionDescriptor.of(I, A, A));
        detach   = fn("VarLed_Detach",   FunctionDescriptor.ofVoid(A));
        destroy  = fn("VarLed_Destroy",  FunctionDescriptor.of(I, A));
        register = fn("VarLed_Register", FunctionDescriptor.of(I, A, A, I, A));
        lookup   = fn("VarLed_Lookup",   FunctionDescriptor.of(I, A, A, A));
        setI64   = fn("VarLed_SetI64",   FunctionDescriptor.of(I, A, S, J));
        getI64   = fn("VarLed_GetI64",   FunctionDescriptor.of(I, A, S, A));
        setF64   = fn("VarLed_SetF64",   FunctionDescriptor.of(I, A, S, D));
        getF64   = fn("VarLed_GetF64",   FunctionDescriptor.of(I, A, S, A));
        setBytes = fn("VarLed_SetBytes", FunctionDescriptor.of(I, A, S, A, J));
        getBytes = fn("VarLed_GetBytes", FunctionDescriptor.of(I, A, S, A, J, A));
    }

    static void check(Object rc, String op) {
        if ((int) rc != 0) throw new IllegalStateException(op + " failed: VarLed error " + rc);
    }
    static MemorySegment cstr(Arena a, String s) {
        byte[] b = s.getBytes(StandardCharsets.UTF_8);
        MemorySegment m = a.allocate(b.length + 1);
        MemorySegment.copy(b, 0, m, ValueLayout.JAVA_BYTE, 0, b.length);
        m.set(ValueLayout.JAVA_BYTE, b.length, (byte) 0);
        return m;
    }
    static short reg(Arena a, MemorySegment h, String name, int type) throws Throwable {
        MemorySegment out = a.allocate(2);
        check((int) register.invoke(h, cstr(a, name), type, out), "VarLed_Register(" + name + ")");
        return out.get(S, 0);
    }
    static short find(Arena a, MemorySegment h, String name) throws Throwable {
        MemorySegment out = a.allocate(2);
        check((int) lookup.invoke(h, cstr(a, name), out), "VarLed_Lookup(" + name + ")");
        return out.get(S, 0);
    }
    static MemorySegment open(Arena a, String region, boolean make) throws Throwable {
        MemorySegment out = a.allocate(A);
        if (make) check((int) create.invoke(cstr(a, region), 0L, out), "VarLed_CreateOrAttach");
        else      check((int) attach.invoke(cstr(a, region), out), "VarLed_Attach");
        return out.get(A, 0);
    }

    public static void main(String[] args) throws Throwable {
        String cmd = args.length > 0 ? args[0] : "read", region = args.length > 1 ? args[1] : "cross_language_demo";
        try (Arena a = Arena.ofConfined()) {
            init(a);
            switch (cmd) {
                case "publish" -> {
                    MemorySegment h = open(a, region, true);
                    try {
                        short c = reg(a, h, "counter", VL_I64), t = reg(a, h, "temperature", VL_F64), s = reg(a, h, "status", VL_STRING);
                        check((int) setI64.invoke(h, c, 42L), "VarLed_SetI64");
                        check((int) setF64.invoke(h, t, 23.75), "VarLed_SetF64");
                        byte[] msg = "published by Java".getBytes(StandardCharsets.UTF_8);
                        MemorySegment buf = a.allocate(msg.length);
                        MemorySegment.copy(msg, 0, buf, ValueLayout.JAVA_BYTE, 0, msg.length);
                        check((int) setBytes.invoke(h, s, buf, (long) msg.length), "VarLed_SetBytes");
                        System.out.println("Java published to region '" + region + "'.");
                    } finally { detach.invoke(h); }
                }
                case "read" -> {
                    MemorySegment h = open(a, region, false);
                    try {
                        short c = find(a, h, "counter"), t = find(a, h, "temperature"), s = find(a, h, "status");
                        MemorySegment i = a.allocate(8), f = a.allocate(8), len = a.allocate(8), buf = a.allocate(4096);
                        check((int) getI64.invoke(h, c, i), "VarLed_GetI64");
                        check((int) getF64.invoke(h, t, f), "VarLed_GetF64");
                        check((int) getBytes.invoke(h, s, buf, 4096L, len), "VarLed_GetBytes");
                        byte[] raw = buf.asSlice(0, len.get(J, 0)).toArray(ValueLayout.JAVA_BYTE);
                        System.out.println("Java read: counter=" + i.get(J, 0) + ", temperature=" + f.get(D, 0)
                                + ", status=" + new String(raw, StandardCharsets.UTF_8));
                    } finally { detach.invoke(h); }
                }
                case "destroy" -> {
                    check((int) destroy.invoke(cstr(a, region)), "VarLed_Destroy");
                    System.out.println("Destroyed region '" + region + "'.");
                }
                default -> { System.err.println("Usage: <publish|read|destroy> [region-name]"); System.exit(2); }
            }
        }
    }
}
