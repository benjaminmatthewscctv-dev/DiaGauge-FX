#!/usr/bin/env python3
"""Extract the OBD-II DTC table (and PID names / unit strings) from an EK1 Pro / DiaGauge FX OBDDB file.

The vendor ships two databases with identical structure, differing only in the description language:
  Eng_OBDDB_*.bin   descriptions in English (ASCII)
  OBDDB_*.bin       descriptions in Korean (EUC-KR / CP949) - the EK1 Pro is a Korean product

Format (little-endian), recovered by inspection:
  0x00  FF FF FF EA              marker
  0x04  "OBDDB" + NUL pad
  0x0D  u16 version  (0x0262 = 2.62)
  0x10  4 bytes date (BE: YY MM DD .. e.g. 20 21 09 10 = 2021-09-10)
  0x20  master section table: ~97 x u32 offsets

  DTC records live in ascending index runs of 8-byte entries:
        [u16 key][u16 0000][u32 string_offset]
  string_offset points at a NUL-terminated description. The u16 key is the
  standard SAE J2012 2-byte DTC encoding:
        bits 15-14 letter (0=P 1=C 2=B 3=U), bits 13-12 first digit,
        bits 11-0  last three hex digits.

Rather than hard-code every section offset, this walks the whole file and keeps every
8-byte record that points at a valid NUL-terminated string and sits in an ascending
run of such records - which is exactly what the DTC index tables are.

Usage:  python extract_obd.py <Eng_OBDDB.bin> [OBDDB.bin] -o <out_dir>
Writes dtc_english.csv (+ dtc_korean.csv if the second, native-language file is given).
"""
import sys, struct, csv, os, argparse


def dtc_name(key):
    letter = "PCBU"[(key >> 14) & 3]
    return "%s%d%03X" % (letter, (key >> 12) & 3, key & 0x0FFF)


def read_cstr(d, off, enc, maxlen=160):
    end = d.find(b"\x00", off, off + maxlen)
    if end < 0:
        return None
    raw = d[off:end]
    if len(raw) < 2:
        return None
    try:
        s = raw.decode(enc)
    except UnicodeDecodeError:
        return None
    # descriptions are printable text; reject control-char noise
    if any(ord(c) < 0x20 and c not in "\t" for c in s):
        return None
    return s.strip()


def extract_dtcs(d, enc):
    n = len(d)
    found = {}                      # key -> description (last wins; table is sorted so fine)
    i = 0x20
    while i + 8 <= n:
        key, zero, soff = struct.unpack_from("<HHI", d, i)
        if zero == 0 and 0 < soff < n:
            s = read_cstr(d, soff, enc)
            if s and 2 <= len(s) <= 150:
                # confirm it is part of a run: the next record must also be a valid, higher-key entry
                nkey, nzero, nsoff = struct.unpack_from("<HHI", d, i + 8) if i + 16 <= n else (0, 1, 0)
                prev_ok = (i - 8 >= 0x20) and struct.unpack_from("<HHI", d, i - 8)[1] == 0
                if (nzero == 0 and nkey > key and 0 < nsoff < n and read_cstr(d, nsoff, enc)) or prev_ok:
                    found[key] = s
                    i += 8
                    continue
        i += 2
    return found


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("english")
    ap.add_argument("chinese", nargs="?")
    ap.add_argument("-o", "--out", default=".")
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)

    def dump(path, enc, name):
        d = open(path, "rb").read()
        ver = struct.unpack_from("<H", d, 0x0D)[0]
        dtcs = extract_dtcs(d, enc)
        rows = sorted(dtcs.items(), key=lambda kv: dtc_name(kv[0]))
        outp = os.path.join(a.out, name)
        with open(outp, "w", newline="", encoding="utf-8") as f:
            w = csv.writer(f)
            w.writerow(["dtc_code", "key_hex", "description"])
            for key, desc in rows:
                w.writerow([dtc_name(key), "0x%04x" % key, desc])
        cats = {}
        for key in dtcs:
            cats["PCBU"[(key >> 14) & 3]] = cats.get("PCBU"[(key >> 14) & 3], 0) + 1
        print("%s: v%x.%02x -> %s  (%d codes: %s)" % (
            os.path.basename(path), ver >> 8, ver & 0xFF, name, len(rows),
            " ".join("%s %d" % (c, cats[c]) for c in "PCBU" if c in cats)))

    dump(a.english, "ascii", "dtc_english.csv")
    if a.chinese:
        dump(a.chinese, "cp949", "dtc_korean.csv")


if __name__ == "__main__":
    main()
