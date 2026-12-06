#!/usr/bin/env python3
"""Sign an APK the way Android's signapk does: MANIFEST.MF + CERT.SF signed as
raw (attribute-less) PKCS#7 with SHA1withRSA, as Android 2.3's Harmony
JarVerifier expects (it cannot verify jarsigner's authenticated attributes).

usage: signapk_lite.py UNSIGNED.apk OUT.apk CERT.pem KEY.pem [CERT_NAME]

UNSIGNED.apk must already contain every entry except META-INF/. Entries keep
their order; META-INF/MANIFEST.MF, META-INF/<CERT_NAME>.SF and .RSA are added.
"""
import base64, hashlib, os, subprocess, sys, tempfile, zipfile

WRAP = 70  # Java Manifest.make72Safe inserts CRLF+space at column 70


def wrap_line(line):
    """Java java.util.jar.Manifest.make72Safe(), on bytes."""
    b = line.encode("utf-8")
    if len(b) <= 72:
        return b
    out = bytearray()
    idx = 70
    while idx < len(b) - 2:
        b = b[:idx] + b"\r\n " + b[idx:]
        idx += 72
    return b


def manifest_section(name, digest_b64):
    return (wrap_line("Name: " + name) + b"\r\n" +
            wrap_line("SHA1-Digest: " + digest_b64) + b"\r\n\r\n")


def main():
    apk, out, cert, key = sys.argv[1:5]
    cert_name = sys.argv[5] if len(sys.argv) > 5 else "CERT"

    entries = []  # (name, bytes)
    with zipfile.ZipFile(apk) as z:
        for info in z.infolist():
            if info.is_dir():
                continue
            if info.filename.upper().startswith("META-INF/"):
                continue
            entries.append((info.filename, z.read(info.filename)))
    # Deterministic output: the zip's on-disk order varies with the temp dir.
    entries.sort(key=lambda e: e[0])

    manifest = wrap_line("Manifest-Version: 1.0") + b"\r\n" + \
        wrap_line("Created-By: 1.0 (Android SignApk)") + b"\r\n\r\n"
    sections = {}
    for name, data in entries:
        sec = manifest_section(name, base64.b64encode(hashlib.sha1(data).digest()).decode())
        sections[name] = sec
        manifest += sec

    sf = wrap_line("Signature-Version: 1.0") + b"\r\n" + \
        wrap_line("Created-By: 1.0 (Android SignApk)") + b"\r\n" + \
        wrap_line("SHA1-Digest-Manifest: " + base64.b64encode(hashlib.sha1(manifest).digest()).decode()) + \
        b"\r\n\r\n"
    for name, _ in entries:
        sec = sections[name]
        sf += wrap_line("Name: " + name) + b"\r\n" + \
            wrap_line("SHA1-Digest: " + base64.b64encode(hashlib.sha1(sec).digest()).decode()) + \
            b"\r\n\r\n"

    with tempfile.TemporaryDirectory() as td:
        sff = os.path.join(td, "CERT.SF")
        rsa = os.path.join(td, "CERT.RSA")
        with open(sff, "wb") as f:
            f.write(sf)
        subprocess.run(["openssl", "smime", "-sign", "-binary", "-noattr", "-md", "sha1",
                        "-in", sff, "-signer", cert, "-inkey", key,
                        "-outform", "DER", "-out", rsa], check=True)
        # prove the detached signature before writing the archive
        subprocess.run(["openssl", "smime", "-verify", "-binary", "-inform", "DER",
                        "-in", rsa, "-content", sff, "-noverify",
                        "-out", os.path.join(td, "check")], check=True)
        rsa_bytes = open(rsa, "rb").read()

    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        for name, data in entries:
            z.writestr(name, data)
        z.writestr("META-INF/MANIFEST.MF", manifest)
        z.writestr("META-INF/%s.SF" % cert_name, sf)
        z.writestr("META-INF/%s.RSA" % cert_name, rsa_bytes)
    print("signed %s -> %s (%d entries)" % (apk, out, len(entries)))


if __name__ == "__main__":
    main()
