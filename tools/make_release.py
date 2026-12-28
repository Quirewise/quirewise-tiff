#!/usr/bin/env python3
"""Build and verify quirewise-tiff release archives.

Release set (six categories):
  * source archive:  quirewise-tiff-<version>-src.tar.gz and -src.zip
                     (public tracked source, tests, docs, extension list,
                     licenses and the pinned dependency source trees)
  * static bundle:   quirewise-tiff-<version>-<platform>-static.zip
  * shared bundle:   quirewise-tiff-<version>-<platform>-shared.zip
  * public headers:  include/ inside each install bundle
  * CMake package:   lib/cmake/QuirewiseTiff inside each install bundle
  * checksums:       SHA256SUMS next to the archives and a per-file SHA256SUMS
                     inside every archive

The static/shared bundles are staged from clean install prefixes. The source
archive is exported from the committed repository (git archive) plus the
pinned dependency source trees; the working tree must be clean.

``build-all`` is the canonical reproducible release path: it builds the source
archive first, extracts it unmodified, then configures/builds/tests/installs the
static and shared packages from that extracted source (using the bundled
pinned dependency sources) and packages them.  Text members of every archive
are normalized to UTF-8 without BOM and LF, tar.gz/zip members use fixed
timestamps, and PE binaries are linked without build timestamps
(``-Wl,--no-insert-timestamp`` on MinGW, ``/Brepro`` on MSVC), so the same
commit and toolchain reproduce the source/static/shared archives byte-for-byte.

Usage:
  python tools/make_release.py build-all --repo <repo> --deps-root <libraries> \
      --version 0.9.0 --platform win-x64 --work <work> --out <dist>
  python tools/make_release.py build --prefix <install-prefix> --version 0.9.0 \
      --platform win-x64 --mode static --out <dist> [--deps-root <libraries>]
  python tools/make_release.py build --prefix <install-prefix> --version 0.9.0 \
      --platform win-x64 --mode shared --out <dist> [--deps-root <libraries>]
  python tools/make_release.py source --repo <repo> --deps-root <libraries> \
      --version 0.9.0 --out <dist>
  python tools/make_release.py verify --dist <dist-dir>
  python tools/make_release.py verify-bundle --archive <zip|tar.gz>

Determinism: archives use fixed timestamps (1980-01-01 in zip, mtime 0 in
tar.gz), sorted entries and normalized LF text; PE binaries omit build
timestamps.  The same commit and pinned dependency commits therefore produce
the same bytes with the same toolchain.
"""

import argparse
import gzip
import hashlib
import io
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile
import zlib

PACKAGE = "quirewise-tiff"
VERSION = "0.10.1"
DEPENDENCIES = ["quirewise-types", "quirewise-ccitt", "quirewise-deflate",
                "quirewise-jpeg"]
LICENSES = {
    "quirewise-types": "Apache-2.0",
    "quirewise-ccitt": "Apache-2.0",
    "quirewise-deflate": "Apache-2.0",
    "quirewise-jpeg": "Apache-2.0",
}
FIXED_ZIP_TIME = (1980, 1, 1, 0, 0, 0)
REPO_DEFAULT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
TEXT_SUFFIXES = (".c", ".h", ".md", ".txt", ".cmake", ".in", ".json", ".yml",
                 ".yaml", ".py", ".inc", ".gitignore", ".gitattributes",
                 ".mailmap")
TEXT_NAMES = (".gitignore", ".gitattributes", ".mailmap", "LICENSE",
              "CMakeLists.txt", "SHA256SUMS", "VERSION")
DEP_SOURCE_VARS = (
    ("quirewise-types", "QUIREWISE_TYPES_SOURCE_DIR"),
    ("quirewise-ccitt", "QUIREWISE_CCITT_SOURCE_DIR"),
    ("quirewise-deflate", "QUIREWISE_DEFLATE_SOURCE_DIR"),
    ("quirewise-jpeg", "QUIREWISE_JPEG_SOURCE_DIR"),
)


def sha256_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for chunk in iter(lambda: handle.read(1 << 16), b""):
            digest.update(chunk)
    return digest.hexdigest()


def run(command, cwd=None):
    print("+", " ".join(str(part) for part in command), flush=True)
    subprocess.run([str(part) for part in command], cwd=cwd, check=True)


def is_text_entry(name):
    base = os.path.basename(name)
    return name.endswith(TEXT_SUFFIXES) or base in TEXT_NAMES


def normalize_text_tree(root):
    """Rewrite text files under root as UTF-8 without BOM and with LF endings."""
    changed = 0
    for dirpath, dirs, files in os.walk(root):
        dirs[:] = sorted(dirs)
        for name in sorted(files):
            path = os.path.join(dirpath, name)
            rel = os.path.relpath(path, root).replace("\\", "/")
            if not is_text_entry(rel):
                continue
            with open(path, "rb") as handle:
                raw = handle.read()
            try:
                raw.decode("utf-8")
            except UnicodeDecodeError:
                continue
            fixed = raw[3:] if raw.startswith(b"\xef\xbb\xbf") else raw
            fixed = fixed.replace(b"\r\n", b"\n")
            if fixed != raw:
                with open(path, "wb") as handle:
                    handle.write(fixed)
                changed += 1
    if changed:
        print("normalized line endings/BOM in %d text file(s)" % changed)
    return changed


def add_tree(stage, src, rel):
    if not os.path.isdir(src):
        return
    for root, dirs, files in os.walk(src):
        dirs[:] = sorted(d for d in dirs if d != "__pycache__")
        for name in sorted(files):
            src_path = os.path.join(root, name)
            rel_path = os.path.relpath(src_path, src)
            dst_path = os.path.join(stage, rel, rel_path)
            os.makedirs(os.path.dirname(dst_path), exist_ok=True)
            shutil.copy2(src_path, dst_path)


# --------------------------------------------------------------- install bundles

def stage_bundle(prefix, version, platform, mode, stage, deps_root, repo=None):
    name = "%s-%s-%s-%s" % (PACKAGE, version, platform, mode)
    root = os.path.join(stage, name)
    os.makedirs(root, exist_ok=True)
    add_tree(root, os.path.join(prefix, "include"), "include")
    lib_src = os.path.join(prefix, "lib")
    if os.path.isdir(lib_src):
        for entry in sorted(os.listdir(lib_src)):
            src = os.path.join(lib_src, entry)
            if entry == "cmake":
                add_tree(root, src, "lib/cmake")
            elif entry.startswith(("libquirewise_tiff.", "quirewise_tiff.")):
                os.makedirs(os.path.join(root, "lib"), exist_ok=True)
                shutil.copy2(src, os.path.join(root, "lib", entry))
            elif entry.startswith(("libquirewise_types.", "libquirewise_ccitt.",
                                   "libquirewise_deflate.", "libquirewise_jpeg.",
                                   "quirewise_types.", "quirewise_ccitt.",
                                   "quirewise_deflate.", "quirewise_jpeg.")):
                os.makedirs(os.path.join(root, "lib"), exist_ok=True)
                shutil.copy2(src, os.path.join(root, "lib", entry))
    bin_src = os.path.join(prefix, "bin")
    if os.path.isdir(bin_src):
        for entry in sorted(os.listdir(bin_src)):
            lower = entry.lower()
            if entry in ("tifftool.exe", "tifftool") or lower.startswith(
                    ("quirewise_tiff", "libquirewise_tiff")):
                os.makedirs(os.path.join(root, "bin"), exist_ok=True)
                shutil.copy2(os.path.join(bin_src, entry),
                             os.path.join(root, "bin", entry))
    if repo is None:
        repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    for name_ in ("README.md", "CHANGELOG.md", "SECURITY.md", "LICENSE",
                  "DEPENDENCIES.md", "dependencies.json"):
        src = os.path.join(repo, name_)
        if os.path.isfile(src):
            shutil.copy2(src, os.path.join(root, name_))
    add_tree(root, os.path.join(repo, "docs"), "docs")
    add_tree(root, os.path.join(repo, "examples"), "examples")
    if deps_root:
        os.makedirs(os.path.join(root, "licenses"), exist_ok=True)
        for dep in DEPENDENCIES:
            src = os.path.join(deps_root, dep, "LICENSE")
            if os.path.isfile(src):
                shutil.copy2(src, os.path.join(root, "licenses",
                                               dep + "-LICENSE"))
    normalize_text_tree(root)
    write_manifest(root)
    return root, name


def write_manifest(root, skip=("SHA256SUMS",)):
    """Writes a per-file SHA256SUMS (relative to root) and returns its lines."""
    lines = []
    for dirpath, dirs, files in os.walk(root):
        dirs[:] = sorted(dirs)
        for name_ in sorted(files):
            path = os.path.join(dirpath, name_)
            rel = os.path.relpath(path, root).replace("\\", "/")
            if rel in skip:
                continue
            lines.append("%s  %s" % (sha256_file(path), rel))
    lines.sort(key=lambda line: line.split("  ", 1)[1])
    with open(os.path.join(root, "SHA256SUMS"), "w", encoding="utf-8",
              newline="\n") as handle:
        handle.write("\n".join(lines) + "\n")
    return lines


def build_zip(root, name, out_dir):
    os.makedirs(out_dir, exist_ok=True)
    archive = os.path.join(out_dir, name + ".zip")
    entries = []
    for dirpath, dirs, files in os.walk(root):
        dirs[:] = sorted(dirs)
        for file_name in sorted(files):
            path = os.path.join(dirpath, file_name)
            rel = os.path.relpath(path, root).replace("\\", "/")
            entries.append((rel, path))
    entries.sort()
    with zipfile.ZipFile(archive, "w", compression=zipfile.ZIP_DEFLATED,
                         compresslevel=9) as zf:
        for rel, path in entries:
            info = zipfile.ZipInfo(name + "/" + rel, date_time=FIXED_ZIP_TIME)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            with open(path, "rb") as handle:
                zf.writestr(info, handle.read())
    return archive


# ---------------------------------------------------------------- source archive

def git_output(repo, *args):
    return subprocess.run(["git", "-C", str(repo)] + list(args),
                          capture_output=True, check=True)


def git_text(repo, *args):
    return git_output(repo, *args).stdout.decode("utf-8", errors="replace").strip()


def export_git_tree(repo, dest):
    """Extracts tracked files from HEAD (git archive) into dest."""
    data = git_output(repo, "-c", "core.autocrlf=false", "archive",
                      "--format=tar", "HEAD").stdout
    with tarfile.open(fileobj=io.BytesIO(data)) as tf:
        for member in tf.getmembers():
            if not member.isfile():
                continue
            rel = member.name
            parts = rel.split("/")
            if any(part in ("", ".", "..") for part in parts):
                raise SystemExit("unsafe path in git archive: %r" % rel)
            target = os.path.join(dest, *parts)
            os.makedirs(os.path.dirname(target), exist_ok=True)
            extracted = tf.extractfile(member)
            if extracted is None:
                continue
            with open(target, "wb") as handle:
                handle.write(extracted.read())
    return rel_count(dest)


def rel_count(root):
    count = 0
    for dirpath, dirs, files in os.walk(root):
        count += len(files)
    return count


def validate_source_tree(root, own_prefix):
    """Rejects hidden/internal directories, VCS metadata and build outputs."""
    allowed_hidden_dirs = {".github"}
    bad_suffixes = (".pyc", ".o", ".obj", ".a", ".lib", ".exe", ".dll", ".so",
                    ".dylib", ".zip", ".tar.gz", ".tgz")
    problems = []
    for dirpath, dirs, files in os.walk(root):
        for d in dirs:
            if d in ("__pycache__", "build", "dist", "_work"):
                problems.append("build/cache directory: " +
                                os.path.relpath(os.path.join(dirpath, d), root))
            if d.startswith(".") and d not in allowed_hidden_dirs:
                problems.append("hidden/internal directory: " +
                                os.path.relpath(os.path.join(dirpath, d), root))
        for f in files:
            rel = os.path.relpath(os.path.join(dirpath, f), root).replace("\\", "/")
            if f.endswith(bad_suffixes):
                problems.append("build artifact or archive: " + rel)
    required = [
        "LICENSE", "README.md", "CMakeLists.txt", "CHANGELOG.md",
        "DEPENDENCIES.md", "dependencies.json", "docs/capabilities.md",
        "docs/source-build.md", "docs/migration-from-image.md",
        "include/quirewise/tiff/tiff.h", "src/tiff_encode.c",
        "src/tiff_decode.c", "src/tiff_parse.c", "src/tiff_api.c",
        "tests/data/PROVENANCE.md", "tests/data/corpus.json",
        "examples/consumer.c", "tools/make_release.py",
        "deps/README.md",
    ] + ["deps/%s/CMakeLists.txt" % dep for dep in DEPENDENCIES]
    for rel in required:
        if not os.path.isfile(os.path.join(root, rel)):
            problems.append("missing required file: " + rel)
    if problems:
        raise SystemExit("source archive validation failed: " +
                         "; ".join(problems))


def write_tar_gz(root, base_name, out_path, entries):
    with open(out_path, "wb") as raw:
        with gzip.GzipFile(filename="", mode="wb", fileobj=raw, mtime=0) as gz:
            with tarfile.open(fileobj=gz, mode="w") as tf:
                for rel, path in entries:
                    info = tarfile.TarInfo(name=base_name + "/" + rel)
                    info.size = os.path.getsize(path)
                    info.mtime = 0
                    info.mode = 0o644
                    info.uid = 0
                    info.gid = 0
                    info.uname = ""
                    info.gname = ""
                    with open(path, "rb") as handle:
                        tf.addfile(info, handle)


def write_source_zip(root, base_name, out_path, entries):
    with zipfile.ZipFile(out_path, "w", compression=zipfile.ZIP_DEFLATED,
                         compresslevel=9) as zf:
        for rel, path in entries:
            info = zipfile.ZipInfo(base_name + "/" + rel,
                                   date_time=FIXED_ZIP_TIME)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = 0o644 << 16
            with open(path, "rb") as handle:
                zf.writestr(info, handle.read())


def archive_source(repo, deps_root, version, out_dir, allow_dirty=False):
    repo = os.path.abspath(repo)
    deps_root = os.path.abspath(deps_root)
    out_dir = os.path.abspath(out_dir)
    git = shutil.which("git")
    if not git:
        raise SystemExit("git is required for the source archive")
    if not os.path.isdir(os.path.join(repo, ".git")):
        raise SystemExit("source archive needs a git checkout: %s" % repo)
    dirty = git_text(repo, "status", "--porcelain")
    if dirty and not allow_dirty:
        raise SystemExit("working tree is dirty; commit before building the "
                         "source archive (or pass --allow-dirty for a draft)")
    head = git_text(repo, "rev-parse", "HEAD")
    pins = []
    for dep in DEPENDENCIES:
        dep_repo = os.path.join(deps_root, dep)
        if not os.path.isdir(os.path.join(dep_repo, ".git")):
            raise SystemExit("dependency git checkout missing: %s" % dep_repo)
        dep_dirty = git_text(dep_repo, "status", "--porcelain")
        if dep_dirty and not allow_dirty:
            raise SystemExit("dependency tree is dirty: %s" % dep)
        pins.append((dep, git_text(dep_repo, "rev-parse", "HEAD")))
    base_name = "%s-%s" % (PACKAGE, version)
    os.makedirs(out_dir, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        root = os.path.join(tmp, base_name)
        os.makedirs(root)
        export_git_tree(repo, root)
        os.makedirs(os.path.join(root, "deps"), exist_ok=True)
        for dep, _ in pins:
            export_git_tree(os.path.join(deps_root, dep),
                            os.path.join(root, "deps", dep))
        readme = ["# Bundled dependency sources", "",
                  "The source archive includes the pinned source trees of the",
                  "four declared dependencies so the release can be built in an",
                  "empty directory without network access. Each tree was",
                  "exported from its tracked commit (no VCS metadata or build",
                  "outputs). All are Apache-2.0 licensed; see each directory's LICENSE.",
                  "", "| Dependency | Commit | License |", "|---|---|---|"]
        for dep, commit in pins:
            readme.append("| `%s` | `%s` | %s |" %
                          (dep, commit, LICENSES[dep]))
        readme += ["", "Build instructions: `docs/source-build.md` in the archive root.", ""]
        with open(os.path.join(root, "deps", "README.md"), "w",
                  encoding="utf-8", newline="\n") as handle:
            handle.write("\n".join(readme))
        normalize_text_tree(root)
        validate_source_tree(root, base_name)
        write_manifest(root)
        entries = []
        for dirpath, dirs, files in os.walk(root):
            dirs[:] = sorted(dirs)
            for f in sorted(files):
                path = os.path.join(dirpath, f)
                rel = os.path.relpath(path, root).replace("\\", "/")
                entries.append((rel, path))
        entries.sort()
        tar_path = os.path.join(out_dir, base_name + "-src.tar.gz")
        zip_path = os.path.join(out_dir, base_name + "-src.zip")
        write_tar_gz(root, base_name, tar_path, entries)
        write_source_zip(root, base_name, zip_path, entries)
        print("source archive from %s (deps %s)" %
              (head, ", ".join("%s@%s" % (d, c[:12]) for d, c in pins)))
        return [tar_path, zip_path]


def build_from_source(args):
    """Build source/static/shared archives from the unmodified source archive.

    The source archive is produced first, extracted into a fresh directory and
    then used as the only input for the static and shared builds (bundled
    pinned dependency sources are supplied as ``*_SOURCE_DIR`` subprojects).
    This keeps the release bundles reproducible from the published source.
    """
    repo = os.path.abspath(args.repo)
    deps_root = os.path.abspath(args.deps_root)
    out_dir = os.path.abspath(args.out)
    work = os.path.abspath(args.work)
    version = args.version or VERSION
    platform = args.platform
    if work in (repo, out_dir) or out_dir in (repo, work):
        raise SystemExit("work, dist and repo must be separate directories")
    if os.path.isdir(work):
        shutil.rmtree(work)
    os.makedirs(work)
    os.makedirs(out_dir, exist_ok=True)
    for entry in sorted(os.listdir(out_dir)):
        path = os.path.join(out_dir, entry)
        if entry == "SHA256SUMS" or entry.startswith(
                "%s-%s-" % (PACKAGE, version)):
            if os.path.isfile(path):
                os.remove(path)

    archives = archive_source(repo, deps_root, version, out_dir,
                              args.allow_dirty)
    src_tar = [p for p in archives if p.endswith(".tar.gz")][0]
    src_root = os.path.join(work, "source")
    os.makedirs(src_root)
    with tarfile.open(src_tar, "r:gz") as handle:
        handle.extractall(src_root)
    extracted = os.path.join(src_root, "%s-%s" % (PACKAGE, version))
    if not os.path.isdir(extracted):
        raise SystemExit("source archive did not extract to %s" % extracted)
    for dep, _ in DEP_SOURCE_VARS:
        dep_dir = os.path.join(extracted, "deps", dep)
        if not os.path.isdir(dep_dir):
            raise SystemExit("source archive missing pinned dependency: %s" %
                             dep)

    generator = ["-G", args.generator] if args.generator else []
    compiler = ["-DCMAKE_C_COMPILER=" + args.cc] if args.cc else []
    produced = list(archives)
    for mode in ("static", "shared"):
        build_dir = os.path.join(work, "build-" + mode)
        install_dir = os.path.join(work, "install-" + mode)
        configure = [
            "cmake", "-S", extracted, "-B", build_dir,
            "-DCMAKE_BUILD_TYPE=Release",
        ] + generator + compiler + [
            "-DBUILD_TESTING=ON",
            "-DQUIREWISE_TIFF_BUILD_SHARED=" +
            ("ON" if mode == "shared" else "OFF"),
        ]
        for dep, var in DEP_SOURCE_VARS:
            configure.append("-D%s=%s" % (
                var, os.path.join(extracted, "deps", dep)))
        print("== building %s bundle from extracted source archive ==" % mode)
        run(configure)
        run(["cmake", "--build", build_dir])
        run(["ctest", "--test-dir", build_dir, "--output-on-failure"])
        run(["cmake", "--install", build_dir, "--prefix", install_dir])
        with tempfile.TemporaryDirectory() as stage:
            root, name = stage_bundle(install_dir, version, platform, mode,
                                      stage, os.path.join(extracted, "deps"),
                                      repo=extracted)
            archive = build_zip(root, name, out_dir)
        produced.append(archive)
        print("archive: %s (%d bytes)" % (archive, os.path.getsize(archive)))
        print("sha256:  %s" % sha256_file(archive))

    write_outer_sums(out_dir, produced)
    code = verify(out_dir)
    if code != 0:
        return code
    print("release build complete: %s (source + static + shared + SHA256SUMS)" %
          out_dir)
    return 0


# -------------------------------------------------------------------- checksums

def write_outer_sums(out_dir, archives):
    sums_path = os.path.join(out_dir, "SHA256SUMS")
    existing = {}
    if os.path.isfile(sums_path):
        for line in open(sums_path, encoding="utf-8"):
            parts = line.strip().split("  ", 1)
            if len(parts) == 2:
                existing[parts[1]] = parts[0]
    for archive in archives:
        rel = os.path.basename(archive)
        existing[rel] = sha256_file(archive)
    lines = ["%s  %s" % (existing[rel], rel) for rel in sorted(existing)]
    with open(sums_path, "w", encoding="utf-8", newline="\n") as handle:
        handle.write("\n".join(lines) + "\n")
    return sums_path


def verify(out_dir):
    sums_path = os.path.join(out_dir, "SHA256SUMS")
    if not os.path.isfile(sums_path):
        print("missing %s" % sums_path, file=sys.stderr)
        return 1
    expected = {}
    failures = 0
    for line in open(sums_path, encoding="utf-8"):
        line = line.rstrip("\n")
        if not line:
            continue
        parts = line.split("  ", 1)
        if len(parts) != 2 or len(parts[0]) != 64:
            print("malformed line: %r" % line, file=sys.stderr)
            failures += 1
            continue
        expected[parts[1]] = parts[0]
    actual = {f for f in os.listdir(out_dir)
              if os.path.isfile(os.path.join(out_dir, f)) and f != "SHA256SUMS"}
    for rel in sorted(set(expected) - actual):
        print("missing file: %s" % rel, file=sys.stderr)
        failures += 1
    for rel in sorted(actual - set(expected)):
        print("unexpected file: %s" % rel, file=sys.stderr)
        failures += 1
    for rel in sorted(expected):
        path = os.path.join(out_dir, rel)
        if not os.path.isfile(path):
            continue
        digest = sha256_file(path)
        if digest != expected[rel]:
            print("hash mismatch: %s" % rel, file=sys.stderr)
            failures += 1
        else:
            print("OK %s %s" % (digest, rel))
    if failures:
        print("SHA256SUMS verify: %d failure(s)" % failures, file=sys.stderr)
        return 1
    print("SHA256SUMS verify: %d file(s) ok" % len(expected))
    return 0


def verify_bundle(archive):
    """Verifies the per-file SHA256SUMS stored inside a bundle archive."""
    archive = os.path.abspath(archive)
    name = os.path.basename(archive)
    try:
        if name.endswith((".tar.gz", ".tgz")):
            return verify_tar_bundle(archive)
        return verify_zip_bundle(archive)
    except (OSError, EOFError, ValueError, RuntimeError, zlib.error,
            tarfile.TarError, zipfile.BadZipFile) as exc:
        print("bundle corrupt or unreadable: %s" % exc, file=sys.stderr)
        return 1


def check_manifest(manifest_text, files, label):
    failures = 0
    count = 0
    listed = set()
    for line in manifest_text.splitlines():
        if not line:
            continue
        parts = line.split("  ", 1)
        if len(parts) != 2 or len(parts[0]) != 64:
            print("malformed manifest line: %r" % line, file=sys.stderr)
            failures += 1
            continue
        expected, rel = parts
        listed.add(rel)
        data = files(rel)
        if data is None:
            print("bundle missing: %s" % rel, file=sys.stderr)
            failures += 1
            continue
        count += 1
        if hashlib.sha256(data).hexdigest() != expected:
            print("bundle hash mismatch: %s" % rel, file=sys.stderr)
            failures += 1
    unexpected = sorted(set(files.all_names) - listed - {"SHA256SUMS"})
    for rel in unexpected:
        print("bundle unexpected file: %s" % rel, file=sys.stderr)
        failures += 1
    if failures:
        print("bundle verify (%s): %d failure(s)" % (label, failures),
              file=sys.stderr)
        return 1
    print("bundle verify (%s): %d file(s) ok" % (label, count))
    return 0


class _FileView:
    def __init__(self, read, names):
        self._read = read
        self.all_names = names

    def __call__(self, rel):
        return self._read(rel)


def verify_zip_bundle(archive):
    try:
        with zipfile.ZipFile(archive) as zf:
            names = [n for n in zf.namelist() if not n.endswith("/")]
            manifests = [n for n in names if n.endswith("/SHA256SUMS")]
            if len(manifests) != 1:
                print("bundle has no unique SHA256SUMS", file=sys.stderr)
                return 1
            prefix = manifests[0][: -len("SHA256SUMS")]
            try:
                manifest = zf.read(manifests[0]).decode("utf-8")
            except (KeyError, zipfile.BadZipFile, zlib.error, OSError) as exc:
                print("bundle manifest unreadable: %s" % exc, file=sys.stderr)
                return 1
            relative = {n[len(prefix):]: n for n in names
                        if n.startswith(prefix)}

            def read(rel):
                try:
                    return zf.read(prefix + rel)
                except (KeyError, zipfile.BadZipFile, zlib.error, OSError,
                        EOFError, RuntimeError):
                    return None
            view = _FileView(read, list(relative))
            return check_manifest(manifest, view, os.path.basename(archive))
    except (zipfile.BadZipFile, zlib.error, OSError, EOFError, RuntimeError) as exc:
        print("bundle corrupt or unreadable: %s" % exc, file=sys.stderr)
        return 1


def verify_tar_bundle(archive):
    try:
        with tarfile.open(archive, "r:gz") as tf:
            members = {m.name: m for m in tf.getmembers() if m.isfile()}
            manifests = [n for n in members if n.endswith("/SHA256SUMS")]
            if len(manifests) != 1:
                print("bundle has no unique SHA256SUMS", file=sys.stderr)
                return 1
            prefix = manifests[0][: -len("SHA256SUMS")]
            extracted = tf.extractfile(members[manifests[0]])
            if extracted is None:
                print("bundle SHA256SUMS unreadable", file=sys.stderr)
                return 1
            manifest = extracted.read().decode("utf-8")
            relative = {n[len(prefix):]: n for n in members
                        if n.startswith(prefix)}

            def read(rel):
                member = members.get(prefix + rel)
                if member is None:
                    return None
                handle = tf.extractfile(member)
                if handle is None:
                    return None
                return handle.read()
            view = _FileView(read, list(relative))
            return check_manifest(manifest, view, os.path.basename(archive))
    except (tarfile.TarError, OSError) as exc:
        print("bundle corrupt: %s" % exc, file=sys.stderr)
        return 1


# ------------------------------------------------------------------------- CLI

def command_build(args):
    prefix = os.path.abspath(args.prefix)
    out_dir = os.path.abspath(args.out)
    if not os.path.isdir(prefix):
        raise SystemExit("install prefix missing: %s" % prefix)
    version = args.version or VERSION
    with tempfile.TemporaryDirectory() as stage:
        root, name = stage_bundle(prefix, version, args.platform, args.mode,
                                  stage, args.deps_root)
        archive = build_zip(root, name, out_dir)
    sums = write_outer_sums(out_dir, [archive])
    print("archive: %s (%d bytes)" % (archive, os.path.getsize(archive)))
    print("sha256:  %s" % sha256_file(archive))
    print("sums:    %s" % sums)
    return 0


def command_source(args):
    repo = os.path.abspath(args.repo)
    out_dir = os.path.abspath(args.out)
    version = args.version or VERSION
    archives = archive_source(repo, args.deps_root, version, out_dir,
                              args.allow_dirty)
    sums = write_outer_sums(out_dir, archives)
    for archive in archives:
        print("archive: %s (%d bytes)" % (archive, os.path.getsize(archive)))
        print("sha256:  %s" % sha256_file(archive))
    print("sums:    %s" % sums)
    return 0


def main(argv):
    parser = argparse.ArgumentParser(description=__doc__,
                                     formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    build = sub.add_parser("build", help="package an install prefix (static or shared)")
    build.add_argument("--prefix", required=True)
    build.add_argument("--version", required=True)
    build.add_argument("--platform", required=True)
    build.add_argument("--mode", choices=["static", "shared"], required=True)
    build.add_argument("--out", required=True)
    build.add_argument("--deps-root", default=None)
    build.set_defaults(func=command_build)

    source = sub.add_parser("source", help="build the source archive from git HEAD + pinned dependency sources")
    source.add_argument("--repo", default=REPO_DEFAULT)
    source.add_argument("--deps-root", required=True)
    source.add_argument("--version", default=VERSION)
    source.add_argument("--out", required=True)
    source.add_argument("--allow-dirty", action="store_true")
    source.set_defaults(func=command_source)

    ball = sub.add_parser(
        "build-all",
        help="build source archive, then static/shared bundles from the "
             "extracted source archive")
    ball.add_argument("--repo", default=REPO_DEFAULT)
    ball.add_argument("--deps-root", required=True)
    ball.add_argument("--version", default=VERSION)
    ball.add_argument("--platform", required=True)
    ball.add_argument("--work", required=True)
    ball.add_argument("--out", required=True)
    ball.add_argument("--generator", default="Ninja")
    ball.add_argument("--cc", default="gcc")
    ball.add_argument("--allow-dirty", action="store_true")
    ball.set_defaults(func=build_from_source)

    ver = sub.add_parser("verify", help="verify SHA256SUMS against a dist directory")
    ver.add_argument("--dist", required=True)
    ver.set_defaults(func=lambda a: verify(os.path.abspath(a.dist)))

    vb = sub.add_parser("verify-bundle", help="verify the per-file manifest inside a bundle or source archive")
    vb.add_argument("--archive", required=True)
    vb.set_defaults(func=lambda a: verify_bundle(a.archive))

    args = parser.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
