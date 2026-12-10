// Recovers functions Ghidra's auto-analysis missed in Borderlands2VR.exe (x86-64).
// 1. Every .pdata RUNTIME_FUNCTION whose unwind info is not chained (UNW_FLAG_CHAININFO) starts a
//    function: the compiler wrote these, so they are reliable.
// 2. Every 8-byte aligned 8-byte value in a non-code block that points into .text at a spot that
//    is not inside a function (static initializer tables __xc_a..__xc_z / __xi_a..__xi_z, vtable
//    slots, callback tables) becomes a function when the code just before it ends a function.
// args: [report file]
import ghidra.app.script.GhidraScript;
import ghidra.app.cmd.function.CreateFunctionCmd;
import ghidra.app.cmd.disassemble.DisassembleCommand;
import ghidra.program.model.address.*;
import ghidra.program.model.data.*;
import ghidra.program.model.listing.*;
import ghidra.program.model.mem.*;
import ghidra.program.model.symbol.*;
import java.io.*;
import java.util.*;

public class RecoverFuncs64 extends GhidraScript {
    Memory mem; Listing listing; MemoryBlock text; long base, pref, delta;

    int b(Address t, int back) throws Exception {
        Address a = t.subtract(back);
        return text.contains(a) ? mem.getByte(a) & 0xff : -1;
    }

    boolean plausibleStart(Address t) throws Exception {
        if (!text.contains(t.subtract(1))) return true;
        int p1 = b(t, 1);
        if (p1 == 0xCC || p1 == 0x90 || p1 == 0xC3) return true;
        if (b(t, 3) == 0xC2) return true;
        if (b(t, 5) == 0xE9) return true;
        if (b(t, 2) == 0xEB) return true;
        Instruction prev = listing.getInstructionContaining(t.subtract(1));
        if (prev != null && prev.getMaxAddress().equals(t.subtract(1))) {
            FlowType ft = prev.getFlowType();
            if (ft.isTerminal() || (ft.isJump() && ft.isUnConditional())) return true;
        }
        // raw bytes of an indirect jmp ending right before t (runs of tiny "mov rcx,[g]; mov rax,
        // [rcx]; jmp [rax+N]" thunks that only data points at are never disassembled)
        if (prev == null && indirectJmpBefore(t)) return true;
        return false;
    }

    boolean modrmJmp(int m, int mod) { return (m >> 6) == mod && ((m >> 3) & 7) == 4 && (m & 7) != 4; }
    boolean indirectJmpBefore(Address t) throws Exception {
        if (b(t, 2) == 0xFF && ((b(t, 1) & 0xF8) == 0xE0 || (modrmJmp(b(t, 1), 0) && (b(t, 1) & 7) != 5))) return true;
        if (b(t, 3) == 0xFF && modrmJmp(b(t, 2), 1)) return true;                       // jmp [reg+disp8]
        if (b(t, 4) == 0xFF && b(t, 3) == 0x64 && b(t, 2) == 0x24) return true;         // jmp [rsp+disp8]
        if (b(t, 6) == 0xFF && (modrmJmp(b(t, 5), 2) || b(t, 5) == 0x25)) return true;  // jmp [reg+disp32] / [rip+disp32]
        return false;
    }

    // makes t a function entry; a function that already covers t is split (removed, t created, re-created)
    boolean make(Address t, boolean split) throws Exception {
        if (getFunctionAt(t) != null) return false;
        if (listing.getInstructionAt(t) == null) {
            if (listing.getInstructionContaining(t) != null) return false;
            if (listing.getDefinedDataContaining(t) != null) return false;
            new DisassembleCommand(t, null, true).applyTo(currentProgram, monitor);
            if (listing.getInstructionAt(t) == null) return false;
        }
        Function f = getFunctionContaining(t);
        if (f != null && !split) return false;
        Address fe = null;
        if (f != null) { fe = f.getEntryPoint(); removeFunction(f); }
        boolean ok = new CreateFunctionCmd(t).applyTo(currentProgram, monitor);
        if (fe != null && getFunctionAt(fe) == null) new CreateFunctionCmd(fe).applyTo(currentProgram, monitor);
        return ok && getFunctionAt(t) != null;
    }

    @Override
    public void run() throws Exception {
        mem = currentProgram.getMemory();
        listing = currentProgram.getListing();
        text = mem.getBlock(".text");
        base = currentProgram.getImageBase().getOffset();
        // args: [report file] [preferred base of a DLL rebased by Rebase.java]
        if (getScriptArgs().length > 1) { pref = Long.parseLong(getScriptArgs()[1].replace("0x", ""), 16); delta = base - pref; }
        List<String> report = new ArrayList<>();

        int fromPdata = 0, pdataFail = 0;
        MemoryBlock pdata = mem.getBlock(".pdata");
        if (pdata != null) {
            for (long a = pdata.getStart().getOffset(); a + 12 <= pdata.getEnd().getOffset() + 1; a += 12) {
                long begin = mem.getInt(toAddr(a)) & 0xffffffffL;
                long unwind = mem.getInt(toAddr(a + 8)) & 0xffffffffL;
                if (begin == 0) break;
                if ((unwind & 1) != 0) continue;   // points at another RUNTIME_FUNCTION
                int flags = (mem.getByte(toAddr(base + unwind)) & 0xff) >> 3;
                if ((flags & 4) != 0) continue;    // chained: part of a function, not an entry
                Address t = toAddr(base + begin);
                if (!text.contains(t) || getFunctionAt(t) != null) continue;
                if (make(t, true)) fromPdata++;
                else { pdataFail++; report.add("pdata-fail " + t); }
            }
        }
        println("pdata: +" + fromPdata + " failed=" + pdataFail);

        int made = 0;
        for (int pass = 0; pass < 6; pass++) {
            int before = made;
            for (MemoryBlock blk : mem.getBlocks()) {
                if (blk.isExecute() || !blk.isInitialized()) continue;
                long s = (blk.getStart().getOffset() + 7) & ~7L;
                long e = blk.getEnd().getOffset() - 7;
                for (long a = s; a <= e; a += 8) {
                    long v = mem.getLong(toAddr(a));
                    // rebased DLL: Ghidra moved the addresses but left the data unrelocated
                    if (delta != 0 && v >= pref && v < pref + 0x10000000L) v += delta;
                    if (v < text.getStart().getOffset() || v > text.getEnd().getOffset()) continue;
                    Address t = toAddr(v);
                    Function in = getFunctionContaining(t);
                    if (in != null && in.getEntryPoint().equals(t)) continue;
                    Data dd = listing.getDefinedDataContaining(toAddr(a));
                    if (dd != null && dd.getDataType() instanceof AbstractStringDataType) continue;
                    if (listing.getInstructionAt(t) == null && listing.getInstructionContaining(t) != null) continue;
                    if (in != null) {
                        // a vtable slot pointing inside another function's body: Ghidra ran a
                        // previous function on over int3 padding into a small method (mov eax,4;
                        // ret). Split only where the bytes before end a function.
                        if (listing.getInstructionAt(t) == null || !plausibleStart(t)) continue;
                        if (make(t, true)) { made++; report.add("split-ptr " + t + " from " + Long.toHexString(a) + " (was in " + in.getEntryPoint() + ")"); }
                        continue;
                    }
                    if (!plausibleStart(t)) { report.add("reject " + t + " from " + Long.toHexString(a)); continue; }
                    if (make(t, false)) made++;
                }
            }
            println("pointers pass " + pass + ": +" + (made - before));
            if (made == before) break;
        }
        // 3. addresses taken in code (lea rsi,[f] for vector constructor iterators, callbacks):
        //    every non-flow reference from an instruction to a spot in .text outside every function
        int fromCode = 0;
        ReferenceManager rm = currentProgram.getReferenceManager();
        for (int pass = 0; pass < 4; pass++) {
            TreeSet<Address> want = new TreeSet<>();
            AddressIterator it = rm.getReferenceDestinationIterator(new AddressSet(text.getStart(), text.getEnd()), true);
            while (it.hasNext()) {
                Address t = it.next();
                if (getFunctionContaining(t) != null) continue;
                for (Reference r : rm.getReferencesTo(t)) {
                    if (r.getReferenceType().isFlow()) continue;
                    if (listing.getInstructionAt(r.getFromAddress()) == null) continue;
                    want.add(t); break;
                }
            }
            int before = fromCode;
            for (Address t : want) {
                if (getFunctionContaining(t) != null) continue;
                if (listing.getInstructionAt(t) == null && listing.getInstructionContaining(t) != null) continue;
                if (!plausibleStart(t)) { report.add("reject-code " + t); continue; }
                if (make(t, false)) fromCode++;
            }
            println("code refs pass " + pass + ": wanted=" + want.size() + " +" + (fromCode - before));
            if (fromCode == before) break;
        }
        println("recovered from code refs=" + fromCode);
        if (getScriptArgs().length > 0) {
            try (PrintWriter w = new PrintWriter(new FileWriter(getScriptArgs()[0]))) {
                for (String r : report) w.println(r);
            }
        }
        println("recovered functions: pdata=" + fromPdata + " pointers=" + made);
    }
}
