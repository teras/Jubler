/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

// Generates src/core/os/CharsetTables.cpp: the decode/encode tables of the
// charsets Qt/ICU does not provide but subtitle files still use, taken from the
// Java runtime itself so they are read and written exactly as the Java Jubler
// did. The tables are sorted constant arrays, searched where they lie.
//
//   javac -d /tmp tools/charsets/GenCharsetTables.java
//   java -cp /tmp GenCharsetTables > src/core/os/CharsetTables.cpp
import java.io.*;
import java.nio.*;
import java.nio.charset.*;
import java.util.*;

public class GenCharsetTables {
    // Stateless charsets whose characters are 1-3 bytes: Romanian and the
    // other South-East European languages (ISO-8859-16), and Japanese with the
    // JIS X 0213 characters plain Shift_JIS lacks (x-SJIS_0213).
    static final String[] NAMES = {"ISO-8859-16", "x-SJIS_0213"};

    static final class Seq {
        final byte[] bytes;
        final int[] cps;
        Seq(byte[] b, int[] c) { bytes = b; cps = c; }
    }

    // null = malformed/unmappable, empty = incomplete (needs more bytes)
    static int[] decode(CharsetDecoder d, byte[] in) {
        d.reset();
        CharBuffer out = CharBuffer.allocate(8);
        ByteBuffer bb = ByteBuffer.wrap(in);
        CoderResult r = d.decode(bb, out, true);
        if (r.isError()) return null;
        r = d.flush(out);
        if (r.isError()) return null;
        if (bb.hasRemaining()) return null;
        out.flip();
        if (out.length() == 0) return new int[0];
        return out.toString().codePoints().toArray();
    }

    static boolean incomplete(CharsetDecoder d, byte[] in) {
        d.reset();
        CharBuffer out = CharBuffer.allocate(8);
        ByteBuffer bb = ByteBuffer.wrap(in);
        CoderResult r = d.decode(bb, out, false);   // not end of input
        return r.isUnderflow() && bb.hasRemaining() && out.position() == 0;
    }

    static List<Seq> decodeTable(Charset cs) {
        CharsetDecoder d = cs.newDecoder().onMalformedInput(CodingErrorAction.REPORT).onUnmappableCharacter(CodingErrorAction.REPORT);
        List<Seq> list = new ArrayList<>();
        for (int a = 0; a < 256; a++) {
            byte[] one = {(byte) a};
            int[] cp = decode(d, one);
            if (cp != null && cp.length > 0) { list.add(new Seq(one, cp)); continue; }
            if (!incomplete(d, one)) continue;
            for (int b = 0; b < 256; b++) {
                byte[] two = {(byte) a, (byte) b};
                int[] cp2 = decode(d, two);
                if (cp2 != null && cp2.length > 0) { list.add(new Seq(two, cp2)); continue; }
                if (!incomplete(d, two)) continue;
                for (int c = 0; c < 256; c++) {
                    byte[] three = {(byte) a, (byte) b, (byte) c};
                    int[] cp3 = decode(d, three);
                    if (cp3 != null && cp3.length > 0) list.add(new Seq(three, cp3));
                }
            }
        }
        return list;
    }

    static List<Seq> encodeTable(Charset cs, List<Seq> decoded) {
        CharsetEncoder e = cs.newEncoder().onMalformedInput(CodingErrorAction.REPORT).onUnmappableCharacter(CodingErrorAction.REPORT);
        List<Seq> list = new ArrayList<>();
        for (int cp = 0; cp <= 0x10FFFF; cp++) {
            if (cp >= 0xD800 && cp <= 0xDFFF) continue;
            byte[] b = encode(e, new String(Character.toChars(cp)));
            if (b != null) list.add(new Seq(b, new int[]{cp}));
        }
        // Character pairs that encode as one code (e.g. kana + combining mark).
        Set<String> seen = new HashSet<>();
        for (Seq s : decoded) {
            if (s.cps.length < 2) continue;
            String str = new String(s.cps, 0, s.cps.length);
            if (!seen.add(str)) continue;
            byte[] b = encode(e, str);
            if (b != null) list.add(new Seq(b, s.cps));
        }
        return list;
    }

    static byte[] encode(CharsetEncoder e, String s) {
        e.reset();
        ByteBuffer out = ByteBuffer.allocate(16);
        CoderResult r = e.encode(CharBuffer.wrap(s), out, true);
        if (r.isError()) return null;
        r = e.flush(out);
        if (r.isError()) return null;
        out.flip();
        byte[] b = new byte[out.remaining()];
        out.get(b);
        return b.length == 0 ? null : b;
    }

    // A byte sequence of 1-3 bytes as one number: its length in the top byte,
    // the bytes big-endian below. Sorting these sorts by length, then bytes.
    static long key(byte[] b, int len) {
        if (len < 1 || len > 3) throw new IllegalStateException("byte sequence of " + len + " bytes");
        long k = (long) len << 24;
        for (int i = 0; i < len; i++) k |= (long) (b[i] & 0xFF) << (8 * (len - 1 - i));
        return k;
    }

    static String hex(long v) { return "0x" + Long.toHexString(v).toUpperCase(Locale.ROOT); }

    // `rows` as a constant array named `name` of type `type`; nullptr when empty.
    static String array(PrintStream p, String type, String name, List<String> rows) {
        if (rows.isEmpty()) return "nullptr, 0";
        p.print("const " + type + " " + name + "[] = {");
        for (int i = 0; i < rows.size(); i++) {
            if (i % 8 == 0) p.print("\n    ");
            p.print(rows.get(i) + ",");
        }
        p.println("\n};");
        return name + ", " + rows.size();
    }

    public static void main(String[] args) throws Exception {
        PrintStream p = new PrintStream(new FileOutputStream(FileDescriptor.out), true, "UTF-8");
        p.println("/*");
        p.println(" * (c) 2005-2026 by Panayotis Katsaloulis");
        p.println(" * SPDX-License-Identifier: AGPL-3.0-only");
        p.println(" * This file is part of Jubler.");
        p.println(" */");
        p.println();
        p.println("// Generated by tools/charsets/GenCharsetTables.java from the Java runtime " + System.getProperty("java.version") + ". Do not edit.");
        p.println("#include \"core/os/CharsetTables.h\"");
        p.println();
        p.println("namespace CharsetTables {");
        p.println();
        p.println("namespace {");
        p.println();
        StringBuilder reg = new StringBuilder();
        int idx = 0;
        for (String n : NAMES) {
            Charset cs = Charset.forName(n);
            List<Seq> dec = decodeTable(cs);
            List<Seq> enc = encodeTable(cs, dec);

            // Decode: sorted by byte sequence; a two-code-point result points into the pairs.
            TreeMap<Long, int[]> decode = new TreeMap<>();
            TreeSet<Long> prefixes = new TreeSet<>();
            int maxLen = 0;
            for (Seq s : dec) {
                if (s.cps.length > 2) throw new IllegalStateException(n + ": " + s.cps.length + " code points");
                decode.put(key(s.bytes, s.bytes.length), s.cps);
                for (int l = 1; l < s.bytes.length; l++) prefixes.add(key(s.bytes, l));
                maxLen = Math.max(maxLen, s.bytes.length);
            }
            List<String> decodeRows = new ArrayList<>(), pairRows = new ArrayList<>(), prefixRows = new ArrayList<>();
            for (Map.Entry<Long, int[]> e : decode.entrySet()) {
                int[] cps = e.getValue();
                long cp = cps[0];
                if (cps.length == 2) {
                    cp = 0x80000000L | pairRows.size();
                    pairRows.add("{" + hex(cps[0]) + "," + hex(cps[1]) + "}");
                }
                decodeRows.add("{" + hex(e.getKey()) + "," + hex(cp) + "}");
            }
            for (long k : prefixes) prefixRows.add(hex(k));

            // Encode: single code points sorted by code point, pairs by (first, second).
            TreeMap<Long, Long> encode = new TreeMap<>();
            TreeMap<Long, Long> encodePairs = new TreeMap<>();
            for (Seq s : enc) {
                long bytes = key(s.bytes, s.bytes.length);
                if (s.cps.length == 1) encode.put((long) s.cps[0], bytes);
                else encodePairs.put((long) s.cps[0] << 32 | s.cps[1], bytes);
            }
            List<String> encodeRows = new ArrayList<>(), encodePairRows = new ArrayList<>();
            for (Map.Entry<Long, Long> e : encode.entrySet()) encodeRows.add("{" + hex(e.getKey()) + "," + hex(e.getValue()) + "}");
            for (Map.Entry<Long, Long> e : encodePairs.entrySet())
                encodePairRows.add("{" + hex(e.getKey() >>> 32) + "," + hex(e.getKey() & 0xFFFFFFFFL) + "," + hex(e.getValue()) + "}");

            p.println("// " + cs.name());
            String d = array(p, "Decode", "DECODE" + idx, decodeRows);
            String pre = array(p, "std::uint32_t", "PREFIXES" + idx, prefixRows);
            String pa = array(p, "Pair", "PAIRS" + idx, pairRows);
            String en = array(p, "Encode", "ENCODE" + idx, encodeRows);
            String ep = array(p, "EncodePair", "ENCODE_PAIRS" + idx, encodePairRows);
            p.println();

            List<String> names = new ArrayList<>();
            names.add(cs.name());
            names.addAll(new TreeSet<>(cs.aliases()));
            reg.append("    {\"").append(String.join("|", names)).append("\", ").append(maxLen)
               .append(", ").append(d).append(", ").append(pre).append(", ").append(pa)
               .append(", ").append(en).append(", ").append(ep).append("},\n");
            System.err.println(n + ": " + dec.size() + " decode, " + enc.size() + " encode");
            idx++;
        }
        p.println("}  // namespace");
        p.println();
        p.println("const Table TABLES[] = {");
        p.print(reg);
        p.println("};");
        p.println("const int TABLE_COUNT = " + idx + ";");
        p.println();
        p.println("}  // namespace CharsetTables");
    }
}
