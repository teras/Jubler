/*
 * (c) 2005-2026 by Panayotis Katsaloulis
 * SPDX-License-Identifier: AGPL-3.0-only
 * This file is part of Jubler.
 */

#pragma once

#include <cstdint>

// The decode/encode tables of the charsets Qt/ICU lacks but subtitle files
// still use, generated from the Java runtime
// (tools/charsets/GenCharsetTables.java). They are sorted constant arrays,
// searched in place: nothing is unpacked or copied, so a table costs memory
// only for the pages a lookup reads.
//
// A byte sequence of 1-3 bytes is one number: its length in the top byte, the
// bytes big-endian below (0x0200814F is the two bytes 81 4F).
namespace CharsetTables {

constexpr std::uint32_t PAIR = 0x80000000u;   // Decode::cp flag: the rest indexes `pairs`

struct Decode { std::uint32_t bytes, cp; };
struct Pair { std::uint32_t cp1, cp2; };
struct Encode { std::uint32_t cp, bytes; };
struct EncodePair { std::uint32_t cp1, cp2, bytes; };

struct Table {
    const char *names;   // canonical Java name first, then its aliases, '|'-separated
    int maxBytes;        // longest byte sequence of a character
    const Decode *decode; int decodeCount;              // sorted by bytes
    const std::uint32_t *prefixes; int prefixCount;     // sorted: sequences that need more bytes
    const Pair *pairs; int pairCount;                   // two-code-point decodings
    const Encode *encode; int encodeCount;              // sorted by cp
    const EncodePair *encodePairs; int encodePairCount; // sorted by (cp1, cp2): pairs written as one code
};

extern const Table TABLES[];
extern const int TABLE_COUNT;

}  // namespace CharsetTables
