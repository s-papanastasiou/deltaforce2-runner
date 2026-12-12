// SPDX-License-Identifier: GPL-2.0-or-later
// For data addresses inside the code section: the gap between the
// functions around each one, and every relocated reference into that gap.
//   tools/ghidra/run.py DFDataGap.java 456fe4 468a30 ...
//@category DeltaForce
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.FunctionManager;
import ghidra.program.model.mem.Memory;
import ghidra.program.model.reloc.Relocation;

import java.util.Iterator;

public class DFDataGap extends GhidraScript {
    @Override
    public void run() throws Exception {
        FunctionManager fm = currentProgram.getFunctionManager();
        Memory mem = currentProgram.getMemory();
        for (String arg : getScriptArgs()) {
            Address a = toAddr(Long.parseLong(arg.replaceFirst("^0x", ""), 16));
            Function in = fm.getFunctionContaining(a);
            Function before = getFunctionBefore(a);
            Function after = getFunctionAfter(a);
            long lo = before != null ? before.getBody().getMaxAddress().getOffset() + 1 : 0;
            long hi = after != null ? after.getEntryPoint().getOffset() : 0;
            println(String.format("== %s: inside %s; gap %08x..%08x (after %s, before %s)", a,
                    in != null ? in.getName() : "no function", lo, hi,
                    before != null ? before.getName() : "-", after != null ? after.getName() : "-"));
            if (in != null) {
                lo = in.getBody().getMinAddress().getOffset();
                hi = in.getBody().getMaxAddress().getOffset() + 1;
            }
            long minT = Long.MAX_VALUE, maxT = 0;
            int n = 0;
            Iterator<Relocation> it = currentProgram.getRelocationTable().getRelocations();
            while (it.hasNext()) {
                Relocation r = it.next();
                Address site = r.getAddress();
                long v;
                try {
                    v = mem.getInt(site) & 0xffffffffL;
                } catch (Exception e) {
                    continue;
                }
                if (v < lo || v >= hi) continue;
                n++;
                minT = Math.min(minT, v);
                maxT = Math.max(maxT, v);
                Function f = fm.getFunctionContaining(site);
                if (n <= 40)
                    println(String.format("  ref %08x at %s (%s)", v, site, f != null ? f.getName() : "?"));
            }
            println(String.format("  %d references, targets %08x..%08x", n, n > 0 ? minT : 0, maxT));
        }
    }
}
