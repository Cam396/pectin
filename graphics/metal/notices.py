"""Notices travel with the signed Metal plug-in in manual and installer builds."""
from pathlib import Path

PROJECT = Path(__file__).resolve().parents[2]
RESOURCE = Path("Contents/Resources/THIRD_PARTY_NOTICES.txt")


def runtime_notices(project=PROJECT):
    licenses = project / "third_party/licenses"
    sections = [
        ("pectin", project / "LICENSE"),
        ("Cypress Wi-Fi firmware", licenses / "cypress.txt"),
        ("Bluetooth firmware package notice (BCM-LEGAL.txt)", licenses / "broadcom.txt"),
        ("Cam396", licenses / "cam396.txt"),
        ("HEVC context tables from HM-16.22", licenses / "hm.txt"),
        ("WebKit interface declarations", licenses / "webkit.txt"),
        ("LLVM and compiler-rt", licenses / "llvm.txt"),
        ("Mesa", licenses / "mesa.txt"),
        ("Mesa build dependencies", licenses / "mesa-runtime.txt"),
        ("Trusted Firmware-A", licenses / "tf-a.txt"),
        ("Trusted Firmware-A build dependencies", licenses / "tf-a-runtime.txt"),
        ("IMX219 settings adapted from Zephyr\nCopyright (c) 2022-2023 Circuit Valley\n"
         "Copyright (c) 2024-2025 tinyVision.ai Inc.", licenses / "zephyr.txt"),
    ]
    blocks = []
    for title, path in sections:
        notice = path.read_bytes()
        if not notice.strip():
            raise ValueError(f"Empty license notice at {path}")
        blocks.append(title.encode() + b"\n\n" + notice)
    return b"\n\n".join(blocks)


def verify_notices(bundle):
    path = bundle / RESOURCE
    if not path.is_file() or path.read_bytes() != runtime_notices():
        raise ValueError(f"Missing or outdated notices in {bundle.name}. Rebuild the runtime.")
