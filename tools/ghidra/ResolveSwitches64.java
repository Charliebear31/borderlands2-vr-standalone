// Resolves MSVC x64 jump tables Ghidra left as unresolved computed jumps:
//     CMP  idx, N ; JA default            (bound, optional)
//     LEA  base, [imagebase]
//     MOV  r32, dword ptr [base + idx*4 + table_rva]
//     ADD  r64, base
//     JMP  r64
// Each table entry is an image-relative offset of a case. The cases get COMPUTED_JUMP
// references from the jump, are disassembled, and the function body is recomputed, so the
// exporters see them as switch targets inside the function.
// Run after RecoverFuncs64 and before FixCallTargets / ExportFuncs. Arg: report file (optional).
import ghidra.app.script.GhidraScript;
import ghidra.app.cmd.disassemble.DisassembleCommand;
import ghidra.app.cmd.function.CreateFunctionCmd;
import ghidra.program.model.address.*;
import ghidra.program.model.lang.Register;
import ghidra.program.model.listing.*;
import ghidra.program.model.mem.*;
import ghidra.program.model.scalar.Scalar;
import ghidra.program.model.symbol.*;
import java.io.*;
import java.util.*;

public class ResolveSwitches64 extends GhidraScript {
    Register fam(Register r) { return r == null ? null : r.getBaseRegister(); }

    @Override
    public void run() throws Exception {
        Listing listing = currentProgram.getListing();
        Memory mem = currentProgram.getMemory();
        ReferenceManager rm = currentProgram.getReferenceManager();
        long imageBase = currentProgram.getImageBase().getOffset();
        PrintWriter rep = getScriptArgs().length > 0 ? new PrintWriter(new FileWriter(getScriptArgs()[0])) : null;
        List<Instruction> todo = new ArrayList<>();
        for (Instruction ins : listing.getInstructions(true)) {
            FlowType ft = ins.getFlowType();
            if (!ft.isComputed() || !ft.isJump()) continue;
            boolean has = false;
            for (Reference r : ins.getReferencesFrom()) if (r.getReferenceType().isFlow()) has = true;
            if (!has && ins.getNumOperands() == 1 && ins.getRegister(0) != null) todo.add(ins);
        }
        int resolved = 0, cases = 0;
        for (Instruction jmp : todo) {
            Register target = fam(jmp.getRegister(0));
            // walk back: ADD target, base ; MOV target32, [base + idx*4 + disp] ; LEA base, [imagebase]
            Register base = null, idx = null, movBase = null; long table = -1; long bound = -1;
            Instruction q = jmp.getPrevious();
            for (int i = 0; i < 12 && q != null; i++, q = q.getPrevious()) {
                String m = q.getMnemonicString();
                if (m.equals("ADD") && base == null && fam(q.getRegister(0)) == target && q.getRegister(1) != null) {
                    base = fam(q.getRegister(1));
                } else if (m.equals("MOV") && table < 0 && base != null && fam(q.getRegister(0)) == target) {
                    Object[] o = q.getOpObjects(1);
                    Register b = null, x = null; long d = 0; int scale = 0;
                    for (Object e : o) {
                        if (e instanceof Register) { if (b == null) b = (Register) e; else x = (Register) e; }
                        else if (e instanceof Scalar) { long v = ((Scalar) e).getValue(); if (v == 4 && scale == 0) scale = 4; else d = v; }
                    }
                    // the table may be read through another register that also holds the image base
                    if (b != null && x != null && scale == 4) { idx = fam(x); table = d; movBase = fam(b); }
                } else if (m.equals("LEA") && table >= 0 && (fam(q.getRegister(0)) == base || fam(q.getRegister(0)) == movBase)) {
                    Object[] o = q.getOpObjects(1);
                    long v = -1;
                    for (Object e : o) if (e instanceof Address) v = ((Address) e).getOffset(); else if (e instanceof Scalar) v = ((Scalar) e).getValue();
                    if (v != imageBase) { table = -1; break; }
                } else if (m.equals("CMP") && idx != null && fam(q.getRegister(0)) == idx && q.getScalar(1) != null) {
                    bound = q.getScalar(1).getValue();
                    break;
                }
            }
            if (table < 0 || idx == null) { if (rep != null) rep.println("skip " + jmp.getAddress() + " " + jmp); continue; }
            Address tab = toAddr(imageBase + table);
            long n = bound >= 0 ? bound + 1 : 512;
            Function f = getFunctionContaining(jmp.getAddress());
            List<Address> tg = new ArrayList<>();
            for (long i = 0; i < n; i++) {
                int rva;
                try { rva = mem.getInt(tab.add(4 * i)); } catch (Exception e) { break; }
                Address t = toAddr(imageBase + (rva & 0xffffffffL));
                MemoryBlock blk = mem.getBlock(t);
                if (blk == null || !blk.isExecute()) { if (bound >= 0) println("odd entry " + i + " at " + jmp.getAddress()); break; }
                tg.add(t);
            }
            for (Address t : new LinkedHashSet<>(tg)) {
                if (listing.getInstructionAt(t) == null) new DisassembleCommand(t, null, true).applyTo(currentProgram, monitor);
                rm.addMemoryReference(jmp.getAddress(), t, RefType.COMPUTED_JUMP, SourceType.USER_DEFINED, 0);
                cases++;
            }
            if (f != null) CreateFunctionCmd.fixupFunctionBody(currentProgram, f, monitor);
            resolved++;
            if (rep != null) rep.println("switch " + jmp.getAddress() + " table " + tab + " cases " + tg.size() + (bound >= 0 ? "" : " (no bound)"));
        }
        if (rep != null) rep.close();
        println("switches resolved: " + resolved + " of " + todo.size() + " register jumps, cases " + cases);
    }
}
