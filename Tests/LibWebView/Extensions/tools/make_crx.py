#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

# Packs an extension's folder into a signed CRX3 file, as Chromium does, with the openssl command for the RSA parts.
# Usage: make_crx.py <extension folder> <private key .pem> <output .crx>
# The key may be made with: openssl genpkey -algorithm RSA -pkeyopt rsa_keygen_bits:2048 -out key.pem
# https://chromium.googlesource.com/chromium/src/+/main/components/crx_file/crx3.proto

import hashlib
import io
import os
import struct
import subprocess
import sys
import tempfile
import zipfile


def _varint(value):
    out = bytearray()
    while True:
        byte = value & 0x7F
        value >>= 7
        if value:
            out.append(byte | 0x80)
        else:
            out.append(byte)
            return bytes(out)


def _bytes_field(number, payload):
    return _varint(number << 3 | 2) + _varint(len(payload)) + payload


def public_key_der(key_path):
    return subprocess.run(
        ["openssl", "pkey", "-in", key_path, "-pubout", "-outform", "DER"], check=True, capture_output=True
    ).stdout


def extension_id(public_key):
    return "".join(chr(ord("a") + int(digit, 16)) for digit in hashlib.sha256(public_key).hexdigest()[:32])


def zip_folder(directory):
    buffer = io.BytesIO()
    with zipfile.ZipFile(buffer, "w", zipfile.ZIP_DEFLATED) as archive:
        for root, _, files in sorted(os.walk(directory)):
            for name in sorted(files):
                path = os.path.join(root, name)
                archive.write(path, os.path.relpath(path, directory))
    return buffer.getvalue()


def pack(directory, key_path):
    public_key = public_key_der(key_path)
    archive = zip_folder(directory)
    crx_id = hashlib.sha256(public_key).digest()[:16]
    signed_header_data = _bytes_field(1, crx_id)

    signed = b"CRX3 SignedData\x00" + struct.pack("<I", len(signed_header_data)) + signed_header_data + archive
    with tempfile.NamedTemporaryFile() as data:
        data.write(signed)
        data.flush()
        signature = subprocess.run(
            ["openssl", "dgst", "-sha256", "-sign", key_path, data.name], check=True, capture_output=True
        ).stdout

    proof = _bytes_field(1, public_key) + _bytes_field(2, signature)
    header = _bytes_field(2, proof) + _bytes_field(10000, signed_header_data)
    return b"Cr24" + struct.pack("<II", 3, len(header)) + header + archive


def make_key(path):
    subprocess.run(
        ["openssl", "genpkey", "-algorithm", "RSA", "-pkeyopt", "rsa_keygen_bits:2048", "-out", path],
        check=True,
        capture_output=True,
    )


if __name__ == "__main__":
    if len(sys.argv) != 4:
        sys.exit("Usage: make_crx.py <extension folder> <private key .pem> <output .crx>")
    with open(sys.argv[3], "wb") as output:
        output.write(pack(sys.argv[1], sys.argv[2]))
    print(extension_id(public_key_der(sys.argv[2])))
