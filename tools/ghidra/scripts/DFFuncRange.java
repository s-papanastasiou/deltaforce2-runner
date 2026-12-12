// SPDX-License-Identifier: GPL-2.0-or-later
// Functions in an address range: entry, end, size, callers and callees.
//   tools/ghidra/run.py DFFuncRange.java 456f00 45a200
//@category DeltaForce
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.listing.Function;
import ghidra.program.model.listing.FunctionIterator;

public class DFFuncRange extends GhidraScript {
    @Override
    public void run() throws Exception {
        String[] a = getScriptArgs();
        Address lo = toAddr(Long.parseLong(a[0], 16)), hi = toAddr(Long.parseLong(a[1], 16));
        FunctionIterator it = currentProgram.getFunctionManager().getFunctions(lo, true);
        while (it.hasNext()) {
            Function f = it.next();
            if (f.getEntryPoint().compareTo(hi) >= 0) break;
            StringBuilder callers = new StringBuilder();
            for (Function c : f.getCallingFunctions(monitor)) callers.append(c.getEntryPoint()).append(' ');
            StringBuilder callees = new StringBuilder();
            for (Function c : f.getCalledFunctions(monitor)) callees.append(c.getEntryPoint()).append(' ');
            StringBuilder ranges = new StringBuilder();
            for (ghidra.program.model.address.AddressRange r : f.getBody()) ranges.append(r.getMinAddress()).append('-').append(r.getMaxAddress()).append(' ');
            println("   ranges: " + ranges);
            println(String.format("%s..%s %5d bytes  callers: %s callees: %s", f.getEntryPoint(),
                    f.getBody().getMaxAddress(), f.getBody().getNumAddresses(), callers, callees));
        }
    }
}
