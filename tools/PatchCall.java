// Swaps one call inside one method of a .class file for a static call into our own code.
//
//   java tools\PatchCall.java <in.class> <out.class> <method> <owner> <name> <desc> <newOwner> <newName> <newDesc>
//
// Finds the single invokevirtual <owner>.<name><desc> inside <method> and turns it into
// invokestatic <newOwner>.<newName><newDesc>. Same instruction length and same stack effect
// (the receiver becomes the first argument), so nothing else in the class moves.
//
// Used by build-quest.ps1 on JavaSteam's DepotManifest: it saves and loads Steam's file lists with
// unbuffered streams, a few bytes per write, which on the Quest's shared storage takes minutes.
import java.io.*;
import java.nio.file.*;
import java.util.*;

public class PatchCall {
    static byte[] b; static int p;
    static int u1() { return b[p++] & 0xFF; }
    static int u2() { int v = ((b[p] & 0xFF) << 8) | (b[p + 1] & 0xFF); p += 2; return v; }
    static int u4() { int v = ((b[p] & 0xFF) << 24) | ((b[p + 1] & 0xFF) << 16) | ((b[p + 2] & 0xFF) << 8) | (b[p + 3] & 0xFF); p += 4; return v; }

    public static void main(String[] a) throws Exception {
        b = Files.readAllBytes(Paths.get(a[0]));
        String method = a[2], owner = a[3], name = a[4], desc = a[5];
        p = 8;
        int count = u2();
        int[] tag = new int[count], x = new int[count], y = new int[count];
        String[] utf = new String[count];
        for (int i = 1; i < count; i++) {
            int t = tag[i] = u1();
            switch (t) {
                case 1: { int n = u2(); utf[i] = new String(b, p, n, "UTF-8"); p += n; break; } // modified UTF-8 is fine for ASCII names
                case 3: case 4: p += 4; break;
                case 5: case 6: p += 8; i++; break;
                case 7: case 8: case 16: case 19: case 20: x[i] = u2(); break;
                case 9: case 10: case 11: case 12: case 17: case 18: x[i] = u2(); y[i] = u2(); break;
                case 15: p += 3; break;
                default: throw new IllegalStateException("constant tag " + t);
            }
        }
        int cpEnd = p;
        int target = 0;
        for (int i = 1; i < count; i++)
            if (tag[i] == 10 && owner.equals(utf[x[x[i]]]) && name.equals(utf[x[y[i]]]) && desc.equals(utf[y[y[i]]])) target = i;
        if (target == 0) throw new IllegalStateException("no Methodref " + owner + "." + name + desc);

        p += 6;                                   // access, this, super
        int ifc = u2(); p += ifc * 2;
        int fields = u2();
        for (int f = 0; f < fields; f++) { p += 6; skipAttrs(); }
        int methods = u2();
        int patchAt = -1, found = 0;
        for (int m = 0; m < methods; m++) {
            p += 2; String mn = utf[u2()]; p += 2;
            int attrs = u2();
            for (int k = 0; k < attrs; k++) {
                String an = utf[u2()]; int len = u4(); int start = p;
                if (mn.equals(method) && an.equals("Code")) {
                    p += 4; int codeLen = u4(); int code = p;
                    for (int i = code; i + 2 < code + codeLen; i++)
                        if ((b[i] & 0xFF) == 0xB6 && (((b[i + 1] & 0xFF) << 8) | (b[i + 2] & 0xFF)) == target) { patchAt = i; found++; }
                }
                p = start + len;
            }
        }
        if (found != 1) throw new IllegalStateException("expected 1 call in " + method + ", found " + found);

        ByteArrayOutputStream extra = new ByteArrayOutputStream();
        DataOutputStream d = new DataOutputStream(extra);
        int n = count;
        int uOwner = n++; d.writeByte(1); d.writeUTF(a[6]);
        int cls = n++;    d.writeByte(7); d.writeShort(uOwner);
        int uName = n++;  d.writeByte(1); d.writeUTF(a[7]);
        int uDesc = n++;  d.writeByte(1); d.writeUTF(a[8]);
        int nat = n++;    d.writeByte(12); d.writeShort(uName); d.writeShort(uDesc);
        int ref = n++;    d.writeByte(10); d.writeShort(cls); d.writeShort(nat);

        b[patchAt] = (byte) 0xB8;
        b[patchAt + 1] = (byte) (ref >> 8);
        b[patchAt + 2] = (byte) ref;

        ByteArrayOutputStream out = new ByteArrayOutputStream();
        out.write(b, 0, 8);
        out.write(n >> 8); out.write(n);
        out.write(b, 10, cpEnd - 10);
        extra.writeTo(out);
        out.write(b, cpEnd, b.length - cpEnd);
        Files.write(Paths.get(a[1]), out.toByteArray());
        System.out.println("patched " + method + ": " + owner + "." + name + " -> " + a[6] + "." + a[7]);
    }
    static void skipAttrs() { int n = u2(); for (int i = 0; i < n; i++) { p += 2; int len = u4(); p += len; } }
}
