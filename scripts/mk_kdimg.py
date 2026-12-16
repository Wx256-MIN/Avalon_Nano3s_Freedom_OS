#!/usr/bin/env python3
"""
Canaan K230 KDIMG Firmware Packaging and Verification Tool
Reverse engineered for Nano3S Freedom OS from stock Canaan firmware.

Container Structure:
- 0x0000: Global Header (512 bytes)
    0x00: Magic 0x27CB8F93
    0x04: Header CRC32 (with bytes 4..7 zeroed)
    0x08: Reserved (0)
    0x0C: Version (1)
    0x10: Partition count
    0x14: Partition table CRC32
    0x18: Version string (32 bytes ASCII)
    0x38: Chip identifier (32 bytes ASCII, e.g. 'K230')
    0x58: Model identifier (32 bytes ASCII, e.g. 'K230_nano3')
- 0x0200: Partition Descriptors (256 bytes per partition)
    0x00: Partition Magic 0x91DF6DA4
    0x04: Flash Address (uint32)
    0x08: Image Size (uint32)
    0x0C: MTD Partition Size (uint32)
    0x10: Flash Reserved/Limit Size (uint32)
    0x14: Reserved (0)
    0x18: File Offset in KDIMG (uint32)
    0x1C: Payload Size in KDIMG (uint32)
    0x20: SHA-256 Digest of Payload (32 bytes)
    0x40: Partition Name (64 bytes ASCII)
    0x80: Reserved (128 bytes zero)
- Payloads aligned to 64KB/4KB boundary starting at 0x10000.
"""

import os
import sys
import json
import struct
import zlib
import hashlib
import argparse

KDIMG_MAGIC = 0x27CB8F93
PART_MAGIC  = 0x91DF6DA4
HEADER_SIZE = 512
DESC_SIZE   = 256
PAYLOAD_ALIGN = 0x10000  # Initial payload alignment (64KB)
CHUNK_ALIGN   = 0x1000   # Subsequent payload alignment (4KB)

def parse_kdimg(kdimg_path):
    with open(kdimg_path, "rb") as f:
        hdr = f.read(HEADER_SIZE)
        if len(hdr) < HEADER_SIZE:
            raise ValueError("File too short for KDIMG header")

        magic, hdr_crc, _, ver, num_parts, ptable_crc = struct.unpack("<6I", hdr[:24])
        if magic != KDIMG_MAGIC:
            raise ValueError(f"Invalid KDIMG magic: 0x{magic:08X} (expected 0x{KDIMG_MAGIC:08X})")

        # Verify header CRC
        calc_hdr_crc = zlib.crc32(hdr[:4] + b"\x00\x00\x00\x00" + hdr[8:])
        if calc_hdr_crc != hdr_crc:
            raise ValueError(f"Header CRC mismatch: 0x{calc_hdr_crc:08X} != 0x{hdr_crc:08X}")

        ver_str = hdr[0x18:0x38].split(b"\x00")[0].decode("ascii", errors="replace")
        chip_str = hdr[0x38:0x58].split(b"\x00")[0].decode("ascii", errors="replace")
        model_str = hdr[0x58:0x78].split(b"\x00")[0].decode("ascii", errors="replace")

        descs_raw = f.read(num_parts * DESC_SIZE)
        calc_ptable_crc = zlib.crc32(descs_raw)
        if calc_ptable_crc != ptable_crc:
            raise ValueError(f"Partition table CRC mismatch: 0x{calc_ptable_crc:08X} != 0x{ptable_crc:08X}")

        partitions = []
        for i in range(num_parts):
            chunk = descs_raw[i*DESC_SIZE : (i+1)*DESC_SIZE]
            pmagic, flash_addr, img_sz, mtd_sz, flash_sz, _, file_off, file_sz = struct.unpack("<8I", chunk[:32])
            sha256_stored = chunk[32:64]
            name = chunk[64:128].split(b"\x00")[0].decode("ascii", errors="replace")

            if pmagic != PART_MAGIC:
                raise ValueError(f"Invalid partition magic for {name}: 0x{pmagic:08X}")

            partitions.append({
                "index": i,
                "name": name,
                "flash_addr": flash_addr,
                "img_sz": img_sz,
                "mtd_sz": mtd_sz,
                "flash_sz": flash_sz,
                "file_off": file_off,
                "file_sz": file_sz,
                "sha256": sha256_stored.hex()
            })

    return {
        "version": ver_str,
        "chip": chip_str,
        "model": model_str,
        "partitions": partitions
    }

def verify_kdimg(kdimg_path):
    print(f"[*] Verifying KDIMG: {kdimg_path}")
    info = parse_kdimg(kdimg_path)
    print(f"    Version: {info['version']}")
    print(f"    Chip:    {info['chip']}")
    print(f"    Model:   {info['model']}")
    print(f"    Partitions ({len(info['partitions'])}):")

    with open(kdimg_path, "rb") as f:
        all_ok = True
        for p in info["partitions"]:
            f.seek(p["file_off"])
            payload = f.read(p["img_sz"])
            calc_hash = hashlib.sha256(payload).hexdigest()
            status = "OK" if calc_hash == p["sha256"] else "FAIL"
            if status != "OK":
                all_ok = False
            print(f"    - [{status}] {p['name']:<14} @ 0x{p['flash_addr']:08X} | sz={p['img_sz']:>8} bytes | off=0x{p['file_off']:08X}")
    if all_ok:
        print("[+] All partitions and headers passed integrity verification.")
    else:
        print("[-] One or more partition checksums failed!")
    return all_ok

def unpack_kdimg(kdimg_path, output_dir):
    print(f"[*] Unpacking {kdimg_path} to {output_dir}")
    os.makedirs(output_dir, exist_ok=True)
    info = parse_kdimg(kdimg_path)

    with open(kdimg_path, "rb") as f:
        seen_payloads = {}
        manifest_parts = []
        for p in info["partitions"]:
            filename = f"{p['name']}.bin"
            target_path = os.path.join(output_dir, filename)

            # Check if this partition shares an offset with another
            if p["file_off"] in seen_payloads:
                filename = seen_payloads[p["file_off"]]
            else:
                f.seek(p["file_off"])
                data = f.read(p["img_sz"])
                with open(target_path, "wb") as pf:
                    pf.write(data)
                seen_payloads[p["file_off"]] = filename
                print(f"    Wrote {filename} ({len(data)} bytes)")

            manifest_parts.append({
                "name": p["name"],
                "file": filename,
                "flash_addr": f"0x{p['flash_addr']:08X}",
                "mtd_sz": f"0x{p['mtd_sz']:08X}",
                "flash_sz": f"0x{p['flash_sz']:08X}"
            })

    manifest = {
        "version": info["version"],
        "chip": info["chip"],
        "model": info["model"],
        "partitions": manifest_parts
    }

    manifest_path = os.path.join(output_dir, "kdimg_manifest.json")
    with open(manifest_path, "w") as mf:
        json.dump(manifest, mf, indent=4)
    print(f"[+] Saved manifest to {manifest_path}")

def pack_kdimg(manifest_path, output_kdimg, images_dir=None):
    print(f"[*] Packing KDIMG from {manifest_path} -> {output_kdimg}")
    manifest_dir = os.path.dirname(os.path.abspath(manifest_path))
    if images_dir is None:
        images_dir = manifest_dir

    with open(manifest_path, "r") as mf:
        manifest = json.load(mf)

    ver_str = manifest.get("version", "v1.1.0")
    chip_str = manifest.get("chip", "K230")
    model_str = manifest.get("model", "K230_nano3")
    part_specs = manifest.get("partitions", [])
    num_parts = len(part_specs)

    # First pass: load payloads and compute alignments/offsets
    payload_cache = {}
    packed_payloads = []
    current_file_offset = PAYLOAD_ALIGN

    part_descriptors = []
    for p in part_specs:
        name = p["name"]
        rel_file = p["file"]
        flash_addr = int(p["flash_addr"], 0)
        mtd_sz = int(p.get("mtd_sz", "0"), 0)
        flash_sz = int(p["flash_sz"], 0)
        file_path = os.path.join(images_dir, rel_file)
        if not os.path.isfile(file_path):
            # Fallback to output/ directory or manifest_dir
            repo_root = os.path.dirname(manifest_dir)
            alt_path = os.path.join(repo_root, "output", rel_file)
            if os.path.isfile(alt_path):
                file_path = alt_path
            else:
                alt_manifest = os.path.join(manifest_dir, rel_file)
                if os.path.isfile(alt_manifest):
                    file_path = alt_manifest
                else:
                    raise FileNotFoundError(f"Missing partition payload: {rel_file} (checked {file_path} and {alt_path})")

        if file_path in payload_cache:
            file_off, img_sz, sha256_digest = payload_cache[file_path]
        else:
            with open(file_path, "rb") as f:
                data = f.read()
            img_sz = len(data)
            sha256_digest = hashlib.sha256(data).digest()
            file_off = current_file_offset
            payload_cache[file_path] = (file_off, img_sz, sha256_digest)
            packed_payloads.append((file_off, data))

            # Align next payload
            current_file_offset += img_sz
            rem = current_file_offset % CHUNK_ALIGN
            if rem != 0:
                current_file_offset += (CHUNK_ALIGN - rem)

        desc = bytearray(DESC_SIZE)
        struct.pack_into("<8I", desc, 0,
                         PART_MAGIC,
                         flash_addr,
                         img_sz,
                         mtd_sz,
                         flash_sz,
                         0,
                         file_off,
                         img_sz)
        desc[32:64] = sha256_digest
        name_bytes = name.encode("ascii")[:63]
        desc[64 : 64 + len(name_bytes)] = name_bytes

        part_descriptors.append(bytes(desc))

    # Compute partition table CRC
    all_descs = b"".join(part_descriptors)
    ptable_crc = zlib.crc32(all_descs)

    # Build Global Header
    hdr = bytearray(HEADER_SIZE)
    struct.pack_into("<6I", hdr, 0,
                     KDIMG_MAGIC,
                     0, # CRC placeholder
                     0,
                     1, # Version
                     num_parts,
                     ptable_crc)
    hdr[0x18 : 0x18 + len(ver_str.encode("ascii"))] = ver_str.encode("ascii")
    hdr[0x38 : 0x38 + len(chip_str.encode("ascii"))] = chip_str.encode("ascii")
    hdr[0x58 : 0x58 + len(model_str.encode("ascii"))] = model_str.encode("ascii")

    hdr_crc = zlib.crc32(hdr)
    struct.pack_into("<I", hdr, 4, hdr_crc)

    # Write container
    with open(output_kdimg, "wb") as out_f:
        out_f.write(hdr)
        out_f.write(all_descs)

        # Pad up to PAYLOAD_ALIGN
        pos = out_f.tell()
        if pos < PAYLOAD_ALIGN:
            out_f.write(b"\x00" * (PAYLOAD_ALIGN - pos))

        for file_off, data in packed_payloads:
            out_f.seek(file_off)
            out_f.write(data)

    print(f"[+] Successfully generated {output_kdimg} ({os.path.getsize(output_kdimg)} bytes)")
    return verify_kdimg(output_kdimg)

def main():
    parser = argparse.ArgumentParser(description="K230 KDIMG packaging and verification tool")
    subparsers = parser.add_subparsers(dest="cmd", required=True)

    verify_p = subparsers.add_parser("verify", help="Verify KDIMG integrity")
    verify_p.add_argument("kdimg", help="Path to .kdimg file")

    unpack_p = subparsers.add_parser("unpack", help="Unpack KDIMG into files and manifest")
    unpack_p.add_argument("kdimg", help="Path to .kdimg file")
    unpack_p.add_argument("-o", "--out", default="extracted_kdimg", help="Output directory")

    pack_p = subparsers.add_parser("pack", help="Pack manifest and binaries into KDIMG")
    pack_p.add_argument("manifest", help="Path to kdimg_manifest.json")
    pack_p.add_argument("-o", "--out", required=True, help="Output .kdimg path")
    pack_p.add_argument("-i", "--images-dir", default=None, help="Directory containing partition binaries")

    args = parser.parse_args()
    if args.cmd == "verify":
        if not verify_kdimg(args.kdimg):
            sys.exit(1)
    elif args.cmd == "unpack":
        unpack_kdimg(args.kdimg, args.out)
    elif args.cmd == "pack":
        if not pack_kdimg(args.manifest, args.out, images_dir=args.images_dir):
            sys.exit(1)

if __name__ == "__main__":
    main()
