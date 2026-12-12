// SPDX-License-Identifier: GPL-2.0-or-later
// Recover code Ghidra's auto-analysis misses in Df2.exe, using the PE base
// relocations (every absolute address in the image has one, so they are a
// complete list of pointer locations).
//
//  1. Pointers stored in the data section (DGROUP) that target the code section
//     (AUTO) are function pointers (callbacks, handler tables): disassemble +
//     create function.
//  2. Pointers stored in the code section at locations that are not instructions
//     are Watcom switch jump tables (placed inline before the dispatch code):
//     define them as pointers and disassemble their targets as case labels.
//
// Repeats until nothing new is found, re-running auto-analysis in between.
// Also names the entry point _cstart_ and prints coverage.
// @category DeltaForce

import ghidra.app.cmd.disassemble.DisassembleCommand;
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.*;
import ghidra.program.model.data.PointerDataType;
import ghidra.program.model.listing.*;
import ghidra.program.model.mem.*;

import java.util.*;

public class DFRecoverCode extends GhidraScript {
    record Fixup(long src, long target) {}

    @Override
    protected void run() throws Exception {
        Memory mem = currentProgram.getMemory();
        MemoryBlock code = mem.getBlock("AUTO"), data = mem.getBlock("DGROUP");
        for (Address e : currentProgram.getSymbolTable().getExternalEntryPointIterator()) {
            if (code.contains(e))
                createLabel(e, "_cstart_", true, ghidra.program.model.symbol.SourceType.USER_DEFINED);
        }
        List<Fixup> fixups = loadFixups(mem);
        Listing listing = currentProgram.getListing();

        recoverFromFixups(fixups, code, data, listing);
        report(code);

        // The code section holds almost no data, so the aggressive instruction
        // finder is safe here: it picks up routines only reached through
        // computed calls.
        println("running Aggressive Instruction Finder");
        setAnalysisOption(currentProgram, "Aggressive Instruction Finder", "true");
        analyzeAll(currentProgram);
        recoverFromFixups(fixups, code, data, listing);
        report(code);
    }

    private void recoverFromFixups(List<Fixup> fixups, MemoryBlock code, MemoryBlock data,
                                   Listing listing) throws Exception {
        for (int round = 1; round <= 10; round++) {
            int newFuncs = 0, tables = 0, labels = 0;
            for (Fixup f : fixups) {
                Address src = toAddr(f.src), tgt = toAddr(f.target);
                if (!code.contains(tgt)) continue;
                boolean tgtIsCode = listing.getInstructionAt(tgt) != null;

                if (data.contains(src)) {
                    if (getFunctionAt(tgt) != null || !looksLikeCode(tgt)) continue;
                    if (listing.getInstructionContaining(tgt) != null && !tgtIsCode) continue;
                    if (!tgtIsCode) disasmAt(tgt);
                    if (listing.getInstructionAt(tgt) != null && createFunction(tgt, null) != null) newFuncs++;
                } else if (code.contains(src) && listing.getInstructionContaining(src) == null) {
                    // A pointer sitting in the code object outside any instruction: jump table entry.
                    if (listing.getDefinedDataAt(src) == null) {
                        try {
                            clearListing(src, src.add(3));
                            createData(src, PointerDataType.dataType);
                            tables++;
                        } catch (Exception e) { /* overlaps something; leave it */ }
                    }
                    if (!tgtIsCode && looksLikeCode(tgt)) {
                        disasmAt(tgt);
                        if (listing.getInstructionAt(tgt) != null) labels++;
                    }
                }
            }
            println(String.format("round %d: %d new functions, %d table entries, %d case labels",
                round, newFuncs, tables, labels));
            if (newFuncs == 0 && tables == 0 && labels == 0) break;
            analyzeChanges(currentProgram);
        }
    }

    private boolean looksLikeCode(Address a) {
        try {
            byte b0 = getByte(a), b1 = getByte(a.add(1));
            return !(b0 == 0 && b1 == 0);  // zero runs are padding / data
        } catch (Exception e) {
            return false;
        }
    }

    private void report(MemoryBlock code) {
        long covered = 0;
        int count = 0;
        AddressSet codeSet = new AddressSet(code.getStart(), code.getEnd());
        for (Function f : currentProgram.getFunctionManager().getFunctions(true)) {
            count++;
            covered += f.getBody().intersect(codeSet).getNumAddresses();
        }
        long insnBytes = 0;
        for (Instruction i : currentProgram.getListing().getInstructions(codeSet, true))
            insnBytes += i.getLength();
        println(String.format("functions: %d; AUTO bytes in functions: %.1f%%; AUTO bytes disassembled: %.1f%%",
            count, 100.0 * covered / code.getSize(), 100.0 * insnBytes / code.getSize()));
    }

    private List<Fixup> loadFixups(Memory mem) throws Exception {
        List<Fixup> out = new ArrayList<>();
        Iterator<ghidra.program.model.reloc.Relocation> it =
            currentProgram.getRelocationTable().getRelocations();
        while (it.hasNext()) {
            Address src = it.next().getAddress();
            try {
                out.add(new Fixup(src.getOffset(), mem.getInt(src) & 0xffffffffL));
            } catch (MemoryAccessException e) { /* uninitialised */ }
        }
        println("loaded " + out.size() + " relocations");
        return out;
    }

    private void disasmAt(Address a) {
        new DisassembleCommand(a, null, true).applyTo(currentProgram, monitor);
    }
}
