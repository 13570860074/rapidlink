"""从安装前缀验证原生 SDK。禁用用户 site，避免项目目录中的绑定掩盖漏装。"""
from pathlib import Path
import re
import sys
from urllib.parse import unquote


def check(prefix):
    for filename in ("README.md", "README-envelope.md", "README-client.md"):
        if not (prefix / filename).is_file():
            raise FileNotFoundError(filename)
    for doc in prefix.rglob("*.md"):
        for path in re.findall(r"\]\(([^)#\s]+)", doc.read_text(encoding="utf-8")):
            if "://" not in path and not (doc.parent / unquote(path)).is_file():
                raise FileNotFoundError(f"{doc.name} -> {path}")

    sys.path.insert(0, str(prefix / "python"))
    import rapidlink_envelope
    from runtime_sdk import RuntimeHost
    from rapidlink_client import RuntimeClient

    codec = prefix / "python" / "rapidlink_envelope"
    if Path(rapidlink_envelope.__file__).parent != codec or not (codec / "py.typed").is_file():
        raise RuntimeError("Missing installed Python Envelope package or py.typed marker")

    for role, endpoint in (("runtime", RuntimeHost), ("client", RuntimeClient)):
        files = [file for folder in ("lib", "bin") for file in (prefix / folder).glob(f"{role}_*")
                 if file.suffix in (".dylib", ".so", ".dll")]
        if len(files) != 1:
            raise RuntimeError(f"Expected one {role} library, got {files}")
        with endpoint(str(files[0])) as instance:
            versions = instance.abi_version(), instance.envelope_version()
        if versions != (1, 1) or (instance.abi_version(), instance.envelope_version()) != versions:
            raise RuntimeError(f"Unexpected {role} SDK versions {versions}")


if __name__ == "__main__":
    check(Path(sys.argv[1]).resolve())
