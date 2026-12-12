// SPDX-License-Identifier: GPL-2.0-or-later
// List imported functions with the functions that call them.
//   tools/ghidra.sh --headless ghidra-project DeltaForce -process Df2.exe \
//       -noanalysis -readOnly -scriptPath tools/ghidra/scripts \
//       -postScript DFImports.java [NAME_SUBSTRING]
// @category DeltaForce

import ghidra.app.script.GhidraScript;
import ghidra.program.model.listing.Function;
import ghidra.program.model.symbol.*;

import java.util.*;

public class DFImports extends GhidraScript {
    @Override
    protected void run() throws Exception {
        String[] args = getScriptArgs();
        String filter = args.length > 0 ? args[0].toLowerCase() : "";
        SymbolTable st = currentProgram.getSymbolTable();
        ReferenceManager rm = currentProgram.getReferenceManager();
        int total = 0;
        for (Symbol s : st.getExternalSymbols()) {
            if (!s.getName().toLowerCase().contains(filter)) continue;
            total++;
            TreeSet<String> callers = new TreeSet<>();
            int refs = 0;
            // Calls go through the IAT pointer (the external's references) or thunks.
            for (Reference r : s.getReferences()) {
                refs++;
                for (Reference r2 : rm.getReferencesTo(r.getFromAddress())) {
                    Function f = getFunctionContaining(r2.getFromAddress());
                    callers.add(f == null ? r2.getFromAddress().toString() : f.getName());
                }
                Function f = getFunctionContaining(r.getFromAddress());
                if (f != null) callers.add(f.getName());
            }
            println(String.format("%-40s %-28s callers: %s", s.getParentNamespace().getName(),
                s.getName(), String.join(" ", callers)));
        }
        println("imports listed: " + total);
    }
}
