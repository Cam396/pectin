# pectin tools

Run the examples from the repository root. The table shows which tools run on the Mac and which run on the Pi.

| Task | Where to start | What it does |
| --- | --- | --- |
| Prepare an external drive | [pectin-prepare](prepare/README.md) on an Apple silicon Mac | Guide a new installation or build the runtime without writing a drive. |
| Find, inspect or mount BOOT | [pectin-boot](storage/boot/README.md) on the Pi | List drives or read status without setup. Select a drive or use the current macOS drive. Mounting requires explicit setup. |
| Inspect a Metal library | [metallib.py](graphics/metallib.py) with Python 3 | Lists functions or architecture slices. Extraction writes files to the destination you choose. |
| Examine V3D command generation | [GPU test source](graphics/gpu_test/gpu_test.c) | The compiled test validates jobs on a Mac with `--offline`. Hardware mode submits jobs to the Pi GPU. |

## Inspect a Metal library

Use a local `.metallib` file you have permission to inspect. Both commands below read the file without extracting anything.

```sh
python3 tools/graphics/metallib.py list path/to/library.metallib
python3 tools/graphics/metallib.py slices path/to/library.metallib
```

`list` prints each function's name, shader type and size. `slices` reports the architectures in a multi-architecture file. A single-library file can produce no slice output.

## Contributing a tool

Group tools by subsystem, such as `graphics/` or `storage/`. Give a tool its own directory when it needs multiple files. Link it here and document where it runs, what it reads or changes, and which actions require administrator access. Keep local device identifiers and credentials out of the repository.
