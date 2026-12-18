// Adapted from the MIT synthetic ExportFixturePcode.java in Static-Recompiler.
import ghidra.app.script.GhidraScript;
import ghidra.program.model.address.Address;
import ghidra.program.model.pcode.PcodeOp;
import ghidra.program.model.pcode.Varnode;
import java.io.PrintWriter;
import java.nio.charset.StandardCharsets;
import java.util.HexFormat;

public class ExportObjectPcode extends GhidraScript {
    private Address uniqueSymbol(String name) {
        var symbols = currentProgram.getSymbolTable().getAllSymbols(true);
        Address result = null;
        while (symbols.hasNext()) {
            var symbol = symbols.next();
            if (!symbol.getName().equals(name) && !symbol.getName().equals("_" + name)) continue;
            var address = symbol.getAddress();
            if (result != null && !result.equals(address)) {
                throw new IllegalStateException("Ambiguous symbol: " + name);
            }
            result = address;
        }
        if (result == null || !result.isMemoryAddress())
            throw new IllegalStateException("Missing memory symbol: " + name);
        return result;
    }

    private String node(Varnode node) {
        if (node == null) return "-";
        var address = node.getAddress();
        var register = currentProgram.getRegister(address, node.getSize());
        return String.format("%s:%x:%d:%s", address.getAddressSpace().getName(),
            node.getOffset(), node.getSize(), register == null ? "-" : register.getName());
    }

    @Override
    public void run() throws Exception {
        var args = getScriptArgs();
        if (args.length == 3 && args[0].equals("--ranges")) {
            if (!currentProgram.getLanguageID().toString().equals("ARM:LE:32:v6"))
                throw new IllegalStateException("Expected ARMv6.");
            var out = java.nio.file.Path.of(args[2]);
            for (String line : java.nio.file.Files.readAllLines(java.nio.file.Path.of(args[1]))) {
                String[] row = line.split("\\t");
                if (row.length != 5 || !row[0].matches("[A-Za-z0-9_]+")) throw new IllegalArgumentException(line);
                Address entry = toAddr(Long.parseLong(row[1],16));
                Address thumb = toAddr(Long.parseLong(row[2],16));
                Address end = toAddr(Long.parseLong(row[3],16));
                writeRange(entry, thumb, end, out.resolve(row[0] + ".pcode.tsv").toString(), true);
            }
            java.nio.file.Files.createFile(out.resolve("complete"));
            return;
        }
        if (args.length != 4 || !currentProgram.getLanguageID().toString().equals("ARM:LE:32:v6")) {
            throw new IllegalStateException("A bounded ARMv6 profile is required.");
        }
        Address entry = uniqueSymbol(args[1]);
        Address end = uniqueSymbol(args[3]);
        Address thumb = args[2].equals("-") ? end : uniqueSymbol(args[2]);
        writeRange(entry, thumb, end, args[0], false);
    }

    private void writeRange(Address entry, Address thumb, Address end, String output, boolean batch) throws Exception {
        var block = currentProgram.getMemory().getBlock(entry);
        if (block == null || !block.isExecute() || !block.isInitialized()
            || !block.contains(end.subtract(1)) || end.subtract(entry) <= 0 || end.subtract(entry) > (64 << 10)
            || thumb.compareTo(entry) < 0 || thumb.compareTo(end) > 0) {
            throw new IllegalStateException("Profile must select a contiguous bounded executable section.");
        }
        var selection = new ghidra.program.model.address.AddressSet(entry, end.subtract(1));
        var relocs = currentProgram.getRelocationTable().getRelocations(selection);
        while (relocs.hasNext()) {
            var reloc = relocs.next();
            if (!batch)
                throw new IllegalStateException("Unqualified relocation in the selected code: " + reloc.getAddress());
        }
        try (PrintWriter out = new PrintWriter(output, StandardCharsets.UTF_8)) {
            out.printf("meta\t%s\t%s\t%x\t%x\t%x\t%x%n", currentProgram.getExecutableFormat(),
                currentProgram.getLanguageID(), entry.getOffset(), thumb.getOffset(),
                end.getOffset(), entry.getAddressSpace().getSpaceID());
            var thumbMode = currentProgram.getRegister("TMode");
            for (Address address = entry; address.compareTo(end) < 0;) {
                monitor.checkCancelled();
                var insn = currentProgram.getListing().getInstructionAt(address);
                int expected = address.compareTo(thumb) < 0 ? 0 : 1;
                if (insn == null) {
                    if (batch) currentProgram.getProgramContext().setValue(thumbMode, address, address,
                        java.math.BigInteger.valueOf(expected));
                    disassemble(address);
                    insn = currentProgram.getListing().getInstructionAt(address);
                }
                if (insn == null || address.add(insn.getLength()).compareTo(end) > 0)
                    throw new IllegalStateException("Undecoded or truncated instruction: " + address);
                var mode = currentProgram.getProgramContext().getValue(thumbMode, address, false);
                if (mode == null || mode.intValue() != expected)
                    throw new IllegalStateException("Unexpected ARM/Thumb mode at " + address);
                out.printf("insn\t%x\t%d\t%s\t%s%n", address.getOffset(), expected,
                    HexFormat.of().formatHex(insn.getBytes()), insn.getMnemonicString());
                for (PcodeOp op : insn.getPcode()) {
                    out.printf("op\t%s\t%s", op.getMnemonic(), node(op.getOutput()));
                    for (Varnode input : op.getInputs()) out.printf("\t%s", node(input));
                    if (op.getOpcode() == PcodeOp.CALLOTHER) {
                        out.printf("\tuser=%s", currentProgram.getLanguage().getUserDefinedOpName((int) op.getInput(0).getOffset()));
                    }
                    out.println();
                }
                if (batch) {
                    var here = new ghidra.program.model.address.AddressSet(address, insn.getMaxAddress());
                    var within = currentProgram.getRelocationTable().getRelocations(here);
                    while (within.hasNext()) {
                        var r = within.next();
                        out.printf("reloc\t%x\t%d\t%s%n", r.getAddress().getOffset(), r.getType(), r.getStatus());
                    }
                }
                address = address.add(insn.getLength());
            }
            if (out.checkError()) throw new IllegalStateException("Could not write P-code export.");
        }
    }
}
