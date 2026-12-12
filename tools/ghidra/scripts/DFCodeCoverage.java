// SPDX-License-Identifier: GPL-2.0-or-later
// How much of the code section (AUTO) is inside functions, instructions
// outside them, data, undefined (and zero) bytes; writes the runs outside
// functions as TSV (start, length, instruction/data/undefined bytes).
// Argument: output file for the runs. See docs/NATIVE.md.
// @category DeltaForce
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.*;
import ghidra.program.model.mem.MemoryBlock;
import java.io.*;

public class DFCodeCoverage extends GhidraScript {
    public void run() throws Exception {
        String[] args = getScriptArgs();
        PrintWriter w = new PrintWriter(new FileWriter(args.length > 0 ? args[0] : "/dev/null"));
        MemoryBlock b = currentProgram.getMemory().getBlock("AUTO");
        Listing l = currentProgram.getListing();
        Address a = b.getStart(), end = b.getEnd();
        long inFn = 0, insn = 0, data = 0, undef = 0, zeros = 0;
        long runStart = -1, runInsn = 0, runData = 0, runUndef = 0;
        while (a.compareTo(end) <= 0) {
            CodeUnit cu = l.getCodeUnitContaining(a);
            if (cu != null && !cu.getMinAddress().equals(a)) { a = a.add(1); continue; }
            long len = cu == null ? 1 : cu.getLength();
            if (getFunctionContaining(a) != null) {
                inFn += len;
                if (runStart >= 0) {
                    w.println(Long.toHexString(runStart) + "\t" + (a.getOffset() - runStart) + "\t" + runInsn + "\t" + runData + "\t" + runUndef);
                    runStart = -1;
                }
            } else {
                if (runStart < 0) { runStart = a.getOffset(); runInsn = runData = runUndef = 0; }
                if (cu instanceof Instruction) { insn += len; runInsn += len; }
                else if (cu instanceof Data && ((Data) cu).isDefined()) { data += len; runData += len; }
                else {
                    undef += len; runUndef += len;
                    if (currentProgram.getMemory().getByte(a) == 0) zeros++;
                }
            }
            a = a.add(len);
        }
        w.close();
        println("AUTO " + b.getSize() + " bytes: in functions " + inFn + ", instructions outside " + insn
            + ", data " + data + ", undefined " + undef + " (zero " + zeros + ")");
    }
}
