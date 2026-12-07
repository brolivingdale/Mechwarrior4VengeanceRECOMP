"""Set up the registry-free launcher in a user-supplied Vengeance game folder."""
import argparse
from pathlib import Path
import shutil
from tempfile import NamedTemporaryFile


def copy_new(source, target):
    if target.exists():
        raise FileExistsError(f"Destination already exists: {target}")
    with NamedTemporaryFile(dir=target.parent, delete=False) as output:
        temporary = Path(output.name)
        with source.open("rb") as data:
            shutil.copyfileobj(data, output)
    try:
        # On Windows rename fails if another process created the destination.
        temporary.rename(target)
    finally:
        temporary.unlink(missing_ok=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("game", type=Path, help="Prepared copy of the Vengeance mod installation")
    parser.add_argument("runtime", type=Path, help="Compatible CL guest image from that installation")
    parser.add_argument(
        "--host", type=Path,
        default=Path(__file__).resolve().parent / "bin" / "MW4x64.exe",
        help="Recompiled Windows host",
    )
    args = parser.parse_args()
    root = args.game.resolve()
    archive = root / "Resource" / "clx.mw4"
    if not archive.is_file() or not (root / "mw4x").is_dir():
        parser.error("the prepared folder must contain Resource/clx.mw4 and mw4x/")
    if not args.host.is_file() or not args.runtime.is_file():
        parser.error("both the host and the locally supplied guest image must exist")
    with args.runtime.open("rb") as runtime:
        image = runtime.read()
    if len(image) < 0x38D000 + 0x4D9000 or not image.startswith(b"MZ") or image.count(b"clx.mw4\0") != 1:
        parser.error("the guest image does not match the expected CL portable layout")
    targets = [root / "MW4x64.exe", root / "mw4x" / "game_runtime.bin"]
    if any(target.exists() for target in targets):
        parser.error("portable launcher files already exist in the prepared folder")
    copy_new(args.runtime, targets[1])
    try:
        copy_new(args.host, targets[0])
    except OSError:
        targets[1].unlink()
        raise
    print(f"Portable launcher staged at {targets[0]}")


if __name__ == "__main__":
    main()
