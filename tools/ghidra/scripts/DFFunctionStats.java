// SPDX-License-Identifier: GPL-2.0-or-later
// Per function: entry, name, bytes, instructions, x87 and MMX instructions,
// callees, callers, thunk, basic blocks (TSV). Argument: output file.
// See docs/NATIVE.md.
// @category DeltaForce
import ghidra.app.script.GhidraScript;
import ghidra.program.model.block.BasicBlockModel;
import ghidra.program.model.block.CodeBlockIterator;
import ghidra.program.model.listing.*;
import ghidra.program.model.address.AddressSetView;
import java.io.*;

public class DFFunctionStats extends GhidraScript {
    public void run() throws Exception {
        String[] args = getScriptArgs();
        PrintWriter w = new PrintWriter(new FileWriter(args.length > 0 ? args[0] : "/dev/stdout"));
        w.println("addr\tname\tbytes\tinsns\tfpu\tmmx\tcallees\tcallers\tthunk\tblocks");
        Listing l = currentProgram.getListing();
        BasicBlockModel bm = new BasicBlockModel(currentProgram);
        FunctionIterator it = currentProgram.getFunctionManager().getFunctions(true);
        while (it.hasNext()) {
            Function f = it.next();
            if (f.isExternal()) continue;
            AddressSetView body = f.getBody();
            int n = 0, fpu = 0, mmx = 0, blocks = 0;
            InstructionIterator ii = l.getInstructions(body, true);
            while (ii.hasNext()) {
                String m = ii.next().getMnemonicString().toUpperCase();
                n++;
                if (m.startsWith("F")) fpu++;
                if ((m.startsWith("P") && !m.startsWith("PUSH") && !m.startsWith("POP") && !m.equals("PAUSE"))
                    || m.equals("MOVQ") || m.equals("MOVD") || m.equals("EMMS")) mmx++;
            }
            CodeBlockIterator cb = bm.getCodeBlocksContaining(body, monitor);
            while (cb.hasNext()) { cb.next(); blocks++; }
            w.println(f.getEntryPoint() + "\t" + f.getName() + "\t" + body.getNumAddresses() + "\t" + n + "\t" + fpu
                + "\t" + mmx + "\t" + f.getCalledFunctions(monitor).size() + "\t" + f.getCallingFunctions(monitor).size()
                + "\t" + f.isThunk() + "\t" + blocks);
        }
        w.close();
    }
}
