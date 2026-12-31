"""固定 clang-format 版本。默认只检查，使用 --write 写入源文件。"""
import argparse
from pathlib import Path
import re
import subprocess

ROOT = Path(__file__).resolve().parents[1]
VERSION = "23.1.8"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--write", action="store_true", help="将格式修正写入源文件")
    args = parser.parse_args()
    try:
        output = subprocess.check_output(["clang-format", "--version"], text=True)
    except FileNotFoundError:
        output = ""
    if not re.search(r"\bversion " + re.escape(VERSION) + r"\b", output):
        parser.error(f"请安装 python -m pip install clang-format=={VERSION}")
    # 不依赖 Git 索引，源码压缩包和刚添加的文件同样可检查。
    ignored = {"node_modules", "dist", "build", "third_party", "3rdparty"}
    sources = sorted(
        str(p.relative_to(ROOT))
        for base in ("host", "client", "common", "envelope", "tests")
        for p in (ROOT / base).rglob("*")
        if p.suffix in {".c", ".cpp", ".h", ".hpp"} and not ignored.intersection(p.relative_to(ROOT).parts)
    )
    flags = ["-i"] if args.write else ["--dry-run", "--Werror", "--ferror-limit=1"]
    print(f"clang-format {VERSION}, {len(sources)} files")
    subprocess.run(["clang-format", *flags, *sources], cwd=ROOT, check=True)


if __name__ == "__main__":
    main()
