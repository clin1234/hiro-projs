"""Create one local Cortex identity and embed the offline panel for Arduino IDE."""
import argparse
import gzip
import hashlib
import json
import os
from pathlib import Path
import secrets
import ssl
import subprocess
from cryptography import x509

ROOT = Path(__file__).resolve().parent
BOARD = ROOT / "hardware_chat"
PRIVATE = ROOT / ".device"


def generate_identity():
    """Keep the signing key off the Pico. Only the local server key goes on it."""
    if PRIVATE.exists():
        return
    PRIVATE.mkdir(mode=0o700)
    label = "cortex-" + secrets.token_hex(3)
    info = {
        "name": label,
        "hotspot": label.capitalize(),
        "password": secrets.token_urlsafe(14),
        "pairing": secrets.token_hex(16),
    }
    (PRIVATE / "identity.json").write_text(json.dumps(info, indent=2))
    (PRIVATE / "san.cnf").write_text(
        f"subjectAltName=DNS:{label}.local,IP:192.168.42.1,IP:192.168.43.1\n"
        "extendedKeyUsage=serverAuth\nbasicConstraints=CA:FALSE\n"
    )

    def openssl(*args):
        subprocess.run(["openssl", *args], cwd=PRIVATE, check=True)

    for role in ("ca", "server"):
        openssl("ecparam", "-name", "prime256v1", "-genkey", "-noout", "-out", role + ".key")
    openssl("req", "-new", "-x509", "-key", "ca.key", "-days", "3650", "-subj",
            f"/CN={label} local CA", "-addext", "basicConstraints=critical,CA:TRUE",
            "-addext", "keyUsage=critical,keyCertSign,cRLSign", "-out", "ca.crt")
    openssl("req", "-new", "-key", "server.key", "-subj", f"/CN={label}.local", "-out", "server.csr")
    openssl("x509", "-req", "-in", "server.csr", "-CA", "ca.crt", "-CAkey", "ca.key",
            "-CAcreateserial", "-days", "365", "-extfile", "san.cnf", "-out", "server.crt")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ca", type=Path, help="Additional PEM roots for a private LLM provider")
    args = parser.parse_args()
    os.umask(0o077)
    generate_identity()
    info = json.loads((PRIVATE / "identity.json").read_text())
    values = {
        "hostName": info["name"],
        "setupSSID": info["hotspot"],
        "setupPassword": info["password"],
        "pairingKey": info["pairing"],
        "serverCert": (PRIVATE / "server.crt").read_text(),
        "serverKey": (PRIVATE / "server.key").read_text(),
    }
    # Keep trust anchors in flash. Construct the validator only for a TLS request.
    roots = ssl.create_default_context().get_ca_certs(binary_form=True)
    if args.ca:
        roots += ssl.create_default_context(cafile=str(args.ca)).get_ca_certs(binary_form=True)
    if not roots:
        parser.error("No trusted root certificates found. Supply a PEM bundle with --ca.")
    with (BOARD / "device.h").open("w") as header:
        for name, value in values.items():
            header.write(f'constexpr char {name}[] = R"PEM({value})PEM";\n')
        header.write("struct Root { unsigned char hash[32]; const unsigned char *der; size_t size; };\n")
        records = []
        for i, der in enumerate(sorted(set(roots))):
            subject = x509.load_der_x509_certificate(der).subject.public_bytes()
            digest = ",".join(map(str, hashlib.sha256(subject).digest()))
            header.write(f"const unsigned char der{i}[] = {{" + ",".join(map(str, der)) + "};\n")
            records.append(f"    {{{{{digest}}}, der{i}, sizeof(der{i})}}")
        header.write("const Root roots[] = {\n" + ",\n".join(records) + "\n};\n")
    data = gzip.compress((ROOT / "index.html").read_bytes(), mtime=0)
    with (BOARD / "panel.h").open("w") as header:
        header.write("const unsigned char panel[] = {\n")
        for i in range(0, len(data), 24):
            header.write("    " + ",".join(str(b) for b in data[i:i + 24]) + ",\n")
        header.write("};\n")
    print(f"Panel ready for {info['name']}.local. See .device/identity.json and .device/ca.crt.")


if __name__ == "__main__":
    main()
