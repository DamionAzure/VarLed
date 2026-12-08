package dev.varled;

import com.sun.jna.Library;
import com.sun.jna.Memory;
import com.sun.jna.Native;
import com.sun.jna.Pointer;
import com.sun.jna.ptr.LongByReference;
import com.sun.jna.ptr.PointerByReference;
import com.sun.jna.ptr.ShortByReference;
import java.nio.charset.StandardCharsets;

/** Java/JNA client for the public VarLed C ABI. */
public final class VarLedDemo {
    private static final int VL_OK = 0, VL_I64 = 1, VL_F64 = 2, VL_STRING = 4;

    private interface VarLed extends Library {
        int VarLed_Create(String name, long arenaMaxBytes, PointerByReference out);
        int VarLed_Attach(String name, PointerByReference out);
        void VarLed_Detach(Pointer handle);
        int VarLed_Destroy(String name);
        int VarLed_Register(Pointer handle, String name, int type, ShortByReference address);
        int VarLed_Lookup(Pointer handle, String name, ShortByReference address);
        int VarLed_SetI64(Pointer handle, short address, long value);
        int VarLed_GetI64(Pointer handle, short address, LongByReference value);
        int VarLed_SetF64(Pointer handle, short address, double value);
        int VarLed_GetF64(Pointer handle, short address, com.sun.jna.ptr.DoubleByReference value);
        int VarLed_SetBytes(Pointer handle, short address, byte[] data, long length);
        int VarLed_GetBytes(Pointer handle, short address, Pointer out, long capacity, LongByReference length);
    }

    private static VarLed loadLibrary() {
        // Set -Djna.library.path=/path/to/VarLed/build or configure java.library.path.
        return Native.load("varled", VarLed.class);
    }
    private static void check(int rc, String operation) {
        if (rc != VL_OK) throw new IllegalStateException(operation + " failed: VarLed error " + rc);
    }
    private static short register(VarLed lib, Pointer h, String name, int type) {
        ShortByReference address = new ShortByReference();
        check(lib.VarLed_Register(h, name, type, address), "VarLed_Register(" + name + ")");
        return address.getValue();
    }
    private static short lookup(VarLed lib, Pointer h, String name) {
        ShortByReference address = new ShortByReference();
        check(lib.VarLed_Lookup(h, name, address), "VarLed_Lookup(" + name + ")");
        return address.getValue();
    }
    private static void publish(String region) {
        VarLed lib = loadLibrary(); PointerByReference out = new PointerByReference();
        check(lib.VarLed_Create(region, 0, out), "VarLed_Create");
        Pointer h = out.getValue();
        try {
            short counter = register(lib, h, "counter", VL_I64);
            short temperature = register(lib, h, "temperature", VL_F64);
            short status = register(lib, h, "status", VL_STRING);
            check(lib.VarLed_SetI64(h, counter, 42L), "VarLed_SetI64");
            check(lib.VarLed_SetF64(h, temperature, 23.75), "VarLed_SetF64");
            byte[] message = "published by Java".getBytes(StandardCharsets.UTF_8);
            check(lib.VarLed_SetBytes(h, status, message, message.length), "VarLed_SetBytes");
            System.out.println("Java published to region '" + region + "'.");
        } finally { lib.VarLed_Detach(h); }
    }
    private static void read(String region) {
        VarLed lib = loadLibrary(); PointerByReference out = new PointerByReference();
        check(lib.VarLed_Attach(region, out), "VarLed_Attach");
        Pointer h = out.getValue();
        try {
            short counter = lookup(lib, h, "counter");
            short temperature = lookup(lib, h, "temperature");
            short status = lookup(lib, h, "status");
            LongByReference i = new LongByReference();
            com.sun.jna.ptr.DoubleByReference f = new com.sun.jna.ptr.DoubleByReference();
            check(lib.VarLed_GetI64(h, counter, i), "VarLed_GetI64");
            check(lib.VarLed_GetF64(h, temperature, f), "VarLed_GetF64");
            // First call obtains the required length if the buffer is too small; use a generous buffer here.
            long capacity = 4096;
            Memory buffer = new Memory(capacity);
            LongByReference length = new LongByReference();
            check(lib.VarLed_GetBytes(h, status, buffer, capacity, length), "VarLed_GetBytes");
            byte[] raw = buffer.getByteArray(0, Math.toIntExact(length.getValue()));
            System.out.printf("Java read: counter=%d, temperature=%s, status=%s%n",
                    i.getValue(), f.getValue(), new String(raw, StandardCharsets.UTF_8));
        } finally { lib.VarLed_Detach(h); }
    }
    private static void destroy(String region) {
        check(loadLibrary().VarLed_Destroy(region), "VarLed_Destroy");
        System.out.println("Destroyed region '" + region + "'.");
    }
    public static void main(String[] args) {
        String command = args.length > 0 ? args[0] : "read";
        String region = args.length > 1 ? args[1] : "cross_language_demo";
        switch (command) {
            case "publish": publish(region); break;
            case "read": read(region); break;
            case "destroy": destroy(region); break;
            default: System.err.println("Usage: mvn exec:java -Dexec.args=\"<publish|read|destroy> [region-name]\""); System.exit(2);
        }
    }
}
