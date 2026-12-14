"""Export and validate the Rocky avionics review site."""

import argparse
from html.parser import HTMLParser
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tempfile
from urllib.parse import unquote, urlsplit


REPO = Path(__file__).resolve().parents[1]
DEFAULT_OUTPUT = REPO.parent / "rocky-avionics-review" / "current"
MANIFEST = ".rocky-avionics-review-files"
LEGACY_DOC = "avionics/rocky-avionics.sdoc"


class PageLinks(HTMLParser):
    """Collect link destinations and anchor names from a generated page."""

    def __init__(self):
        """Start with an empty set of anchors and link destinations."""
        super().__init__()
        self.anchors = set()
        self.links = set()

    def handle_starttag(self, tag, attrs):
        """Record local-link candidates and the names of anchor targets."""
        for key, value in attrs:
            if not value:
                continue
            if key == "id" or (tag == "a" and key == "name"):
                self.anchors.add(value)
            if key in ("href", "src"):
                self.links.add(value)


def validate_html(root):
    """Reject missing local destinations before installing the staged site."""
    if not (root / "index.html").is_file():
        raise ValueError("StrictDoc did not generate html/index.html.")

    pages = {}
    for path in sorted(root.rglob("*.html")):
        page = PageLinks()
        page.feed(path.read_text(encoding="utf-8"))
        page.close()
        pages[path] = page

    # Catch a too-narrow document filter even when all remaining links resolve.
    index = pages[root / "index.html"]
    for source in (REPO / "requirements").rglob("*.sdoc"):
        name = source.relative_to(REPO).as_posix() + ".html"
        document = pages.get(root / name)
        if document is None or name not in index.links:
            raise ValueError(f"Unpublished document: {name}")
        uids = set(re.findall(r"^UID: (.+)$", source.read_text(encoding="utf-8"), re.MULTILINE))
        if missing := uids - document.anchors:
            raise ValueError(f"Missing anchors in {name}: {sorted(missing)}")

    broken = []
    for path, page in pages.items():
        for link in sorted(page.links):
            url = urlsplit(link)
            if url.scheme or url.netloc:
                continue
            target = (path.parent / unquote(url.path)).resolve() if url.path else path
            if target.is_dir():
                target = target / "index.html"

            if target.is_relative_to(root) and target.is_file():
                if not url.fragment or target not in pages:
                    continue
                anchor = unquote(url.fragment)
                if anchor in pages[target].anchors:
                    continue
                # StrictDoc 0.33.1 omits UID anchors in TABLE pages. Confirm the
                # target UID exists in the corresponding main document.
                if target.name.endswith(".sdoc-TABLE.html"):
                    document = pages.get(target.with_name(target.name.removesuffix("-TABLE.html") + ".html"))
                    if document is not None and anchor in document.anchors:
                        continue
            broken.append(f"{path.relative_to(root).as_posix()} -> {link}")
    if broken:
        raise ValueError("Unresolved links in the StrictDoc export:\n" + "\n".join(broken))


def is_link(path):
    """Detect symlinks and Windows reparse points without following them."""
    info = path.lstat()
    return stat.S_ISLNK(info.st_mode) or bool(
        getattr(info, "st_file_attributes", 0) & stat.FILE_ATTRIBUTE_REPARSE_POINT
    )


def previous_files(previous, staged, generated):
    """Read the recorded output paths, or recognize the legacy monolithic export."""
    manifest = previous / MANIFEST
    if os.path.lexists(manifest):
        if is_link(manifest) or not manifest.is_file():
            raise ValueError(f"Expected a regular export manifest at {manifest}.")
        return set(manifest.read_text(encoding="utf-8").splitlines()) | {MANIFEST}

    index = previous / "index.html"
    if not index.is_file() or is_link(index) or f"{LEGACY_DOC}.html".encode() not in index.read_bytes():
        return set()

    # Adopt only known legacy files. Static assets must match the pinned exporter
    # byte-for-byte, except for the project map and search index it generates.
    html_signature = b'name="strictdoc-export-type" content="static"'
    legacy = {name: html_signature for name in ("index.html", "project_configuration.html")}
    legacy.update({
        LEGACY_DOC + suffix: html_signature
        for suffix in (".html", "-TABLE.html", "-TRACE.html", "-DEEP-TRACE.html")
    })
    legacy.update({
        "_static/project_map.js": b"window.StrictDoc.project.map = ",
        "_static/static_html_search_index.js": b"window.StrictDoc.search.index = ",
        LEGACY_DOC + "-chunk-1.js": b'window.StrictDoc.chunks["rocky-avionics.sdoc-chunk-1"]',
        LEGACY_DOC + "-chunk-2.js": b'window.StrictDoc.chunks["rocky-avionics.sdoc-chunk-2"]',
    })
    managed = set()
    for name, signature in legacy.items():
        source = previous / name
        if source.is_file() and not is_link(source):
            with source.open("rb") as stream:
                if signature in stream.read(4096):
                    managed.add(name)
    for name in generated - managed:
        source = previous / name
        if (
            name.startswith("_static/")
            and source.is_file()
            and not is_link(source)
            and source.read_bytes() == (staged / name).read_bytes()
        ):
            managed.add(name)
    return managed


def preserve_unmanaged(previous, staged, generated):
    """Copy unrelated content into staging, rejecting ambiguous path collisions."""
    if not os.path.lexists(previous):
        return
    if is_link(previous) or not previous.is_dir():
        raise ValueError(f"Expected a review directory at {previous}.")
    managed = previous_files(previous, staged, generated)
    for path in sorted(previous.rglob("*")):
        relative = path.relative_to(previous)
        destination = staged / relative
        if is_link(path):
            raise ValueError(f"Cannot replace the review directory containing a filesystem link at {path}.")
        if path.is_dir():
            destination.mkdir(parents=True, exist_ok=True)
        elif relative.as_posix() not in managed:
            if destination.exists():
                raise ValueError(f"Export would overwrite an unmanaged file at {path}.")
            shutil.copy2(path, destination)


def install_html(staged, output):
    """Install validated HTML and restore the old directory if the rename fails."""
    target = output / "html"
    backup = output / ".rocky-review-previous-html"
    if os.path.lexists(backup):
        raise ValueError(f"A previous review backup already exists at {backup}.")
    has_previous = target.exists()
    if has_previous:
        target.rename(backup)
    try:
        staged.rename(target)
    except OSError:
        if has_previous:
            backup.rename(target)
        raise
    if has_previous:
        shutil.rmtree(backup)


def main():
    """Run the pinned exporter, validate its output, and install the review site."""
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output-dir", type=Path, default=DEFAULT_OUTPUT, help="directory that will contain html/")
    parser.add_argument("--base", help="compare stable record identities to this Git revision")
    args = parser.parse_args()
    output = args.output_dir.resolve()

    try:
        check = [sys.executable, str(REPO / "build/check-avionics-requirements.py")]
        if args.base:
            check.extend(["--base", args.base])
        if subprocess.run(check, cwd=REPO, check=False).returncode:
            return 1
        output.mkdir(parents=True, exist_ok=True)
        with tempfile.TemporaryDirectory(prefix=".rocky-review-", dir=output) as directory:
            staging = Path(directory)
            command = [
                "uvx", "--from", "strictdoc==0.33.1", "strictdoc", "export", "requirements",
                "--config", "requirements/strictdoc_config.py", "--project-title", "Rocky avionics",
                "--output-dir", str(staging), "--no-parallelization",
            ]
            result = subprocess.run(
                command,
                cwd=REPO,
                env={**os.environ, "PYTHONUTF8": "1", "PYTHONDONTWRITEBYTECODE": "1"},
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                encoding="utf-8",
                errors="replace",
                check=False,
            )
            print(result.stdout, end="", flush=True)
            if result.returncode or re.search(r"\b(?:\w*warning|error|deprecation):", result.stdout, re.IGNORECASE):
                raise ValueError("StrictDoc reported an error or warning.")

            staged = staging / "html"
            validate_html(staged)
            generated = {path.relative_to(staged).as_posix() for path in staged.rglob("*") if path.is_file()}
            (staged / MANIFEST).write_text("\n".join(sorted(generated)) + "\n", encoding="utf-8")
            preserve_unmanaged(output / "html", staged, generated)
            install_html(staged, output)
    except (OSError, ValueError) as error:
        print(f"Review export failed: {error}", file=sys.stderr)
        return 1

    print(f"Review site: {output / 'html' / 'index.html'}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
