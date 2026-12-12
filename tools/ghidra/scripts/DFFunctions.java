// SPDX-License-Identifier: GPL-2.0-or-later
// Every function's body ranges and name, one range per line:
//   start end name   (hex, end inclusive)
// For tools/profile.py, which maps sampled addresses to functions.
//   tools/ghidra/run.py DFFunctions.java > build/functions.txt
//@category DeltaForce
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.AddressRange;
import ghidra.program.model.listing.Function;

public class DFFunctions extends GhidraScript {
    @Override
    public void run() throws Exception {
        for (Function f : currentProgram.getFunctionManager().getFunctions(true))
            for (AddressRange r : f.getBody())
                println(String.format("%s %s %s", r.getMinAddress(), r.getMaxAddress(), f.getName()));
    }
}
