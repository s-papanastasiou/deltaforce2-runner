// SPDX-License-Identifier: GPL-2.0-or-later
// Per function: the strings it refers to and the imports it calls (TSV),
// which tells game, NovaLogic library and C library code apart.
// Argument: output file. See docs/NATIVE.md.
// @category DeltaForce
import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.*;
import ghidra.program.model.symbol.Reference;
import java.io.*;
import java.util.*;

public class DFFunctionStrings extends GhidraScript {
    public void run() throws Exception {
        String[] args = getScriptArgs();
        PrintWriter w = new PrintWriter(new FileWriter(args.length > 0 ? args[0] : "/dev/stdout"));
        Listing l = currentProgram.getListing();
        FunctionIterator it = currentProgram.getFunctionManager().getFunctions(true);
        while (it.hasNext()) {
            Function f = it.next();
            if (f.isExternal()) continue;
            Set<String> seen = new LinkedHashSet<>();
            InstructionIterator ii = l.getInstructions(f.getBody(), true);
            while (ii.hasNext()) {
                for (Reference r : ii.next().getReferencesFrom()) {
                    Data d = l.getDataAt(r.getToAddress());
                    if (d != null && d.hasStringValue()) {
                        String s = d.getDefaultValueRepresentation();
                        seen.add((s.length() > 40 ? s.substring(0, 40) : s).replace("\t", " ").replace("\n", " "));
                    }
                    if (r.getReferenceType().isCall()) {
                        Function c = getFunctionAt(r.getToAddress());
                        if (c != null && (c.isExternal() || c.isThunk())) {
                            Function t = c.isThunk() ? c.getThunkedFunction(true) : c;
                            if (t != null && t.isExternal()) seen.add("@" + t.getName());
                        }
                    }
                }
            }
            w.println(f.getEntryPoint() + "\t" + String.join(" | ", seen));
        }
        w.close();
    }
}
