"""Terminal feedback for the local installer build and image preparation."""
from contextlib import contextmanager
import math
import sys
import threading
import time


def display(message, final=False):
    if sys.stderr.isatty():
        print("\r\033[K" + message, end="\n" if final else "", file=sys.stderr, flush=True)
    else:
        print(message, file=sys.stderr, flush=True)


@contextmanager
def activity(label):
    """Show elapsed time for tools that don't report a measurable total."""
    started = time.monotonic()
    stop = threading.Event()

    def refresh():
        while not stop.wait(1 if sys.stderr.isatty() else 15):
            display(f"{label}…  {time.monotonic() - started:.0f}s")

    display(label + "…")
    thread = threading.Thread(target=refresh, daemon=True)
    thread.start()
    try:
        yield
    finally:
        stop.set()
        thread.join()
        display(f"{label}  {time.monotonic() - started:.1f}s", final=True)


def stream(label, source, total, consume):
    """Count uncompressed bytes only after the consumer accepts them."""
    if total <= 0:
        raise ValueError(f"Empty input for {label}")
    started = last = time.monotonic()
    done = 0
    interval = 0.5 if sys.stderr.isatty() else 10
    display(f"{label}    0%")
    while chunk := source.read(4 << 20):
        consume(chunk)
        done += len(chunk)
        now = time.monotonic()
        if now - last < interval and done < total:
            continue
        last = now
        rate = done / (now - started)
        seconds = math.ceil((total - done) / rate)
        eta = f"  ETA {seconds // 60:02}:{seconds % 60:02}" if done < total else ""
        display(f"{label}  {100 * done // total:3}%  {done/1e9:.2f}/{total/1e9:.2f} GB"
                f"  {rate/1e6:.1f} MB/s{eta}", final=done >= total)
    if done != total:
        raise ValueError(f"{label} expected {total} bytes and received {done}")
