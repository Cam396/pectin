"""Run CPU entry against instrumented handlers without Apple media."""
from pathlib import Path
import os
import selectors
import time
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
shim = root / "kernel/shim"
tests = root / "tests/cpu"
with tempfile.TemporaryDirectory() as work:
    image = Path(work) / "test.elf"
    build = ["aarch64-elf-gcc", "-ffreestanding", "-nostdlib", "-Os", "-mcpu=cortex-a76",
             "-mgeneral-regs-only", "-I", shim, "-T", shim / "resident.ld",
             "-Wl,--defsym=resident_base=0x40080000,-e,test_entry",
             shim / "cpu.S", tests / "entry.S", tests / "handlers.c", "-o", image]
    small = subprocess.run([*build, "-Wl,--defsym=resident_bytes=2048"], capture_output=True)
    if not small.returncode or b"resident" not in small.stderr:
        raise RuntimeError("The linker did not reject an undersized reservation")
    subprocess.run([*build, "-Wl,--defsym=resident_bytes=65536"], check=True)
    command = ["qemu-system-aarch64", "-machine", "virt,virtualization=on", "-cpu", "cortex-a76",
               "-nodefaults", "-display", "none", "-serial", "stdio", "-nic", "none", "-kernel", image]
    with subprocess.Popen(command, stdout=subprocess.PIPE) as vm, selectors.DefaultSelector() as poll:
        try:
            poll.register(vm.stdout, selectors.EVENT_READ)
            deadline = time.monotonic() + 5
            line = b""
            while b"\n" not in line:
                if not poll.select(max(0, deadline - time.monotonic())):
                    raise TimeoutError(f"Incomplete CPU entry result: {line!r}")
                chunk = os.read(vm.stdout.fileno(), 128)
                if not chunk or len(line) > 256:
                    raise RuntimeError(f"Unexpected CPU console: {line!r}")
                line += chunk
            if line != b"PASS CPU entry and frame\n":
                raise RuntimeError(line)
            print(line.decode().strip())
        finally:
            vm.terminate()
            vm.wait(timeout=3)
