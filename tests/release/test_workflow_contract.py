"""Static contract tests for the release pipeline (design cases W1-W12).

The workflow, CMakeLists.txt, docs and ignore file are parsed as text with the
Python standard library only (no PyYAML, no GitHub calls). Expected values and
tokens come from docs/design/release-pipeline.md sections 3, 4, 6, 7 and 9.2.
"""

import ast
import re
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[2]
WORKFLOW = REPO_ROOT / ".github" / "workflows" / "release.yml"
CMAKE = REPO_ROOT / "CMakeLists.txt"
GITIGNORE = REPO_ROOT / ".gitignore"
PACKAGED_README = REPO_ROOT / "packaging" / "README.txt"
RELEASING_DOC = REPO_ROOT / "docs" / "RELEASING.md"
TESTS_DIR = Path(__file__).resolve().parent

README_TOKENS = [
    "Windows 10",
    "Windows 11",
    "nexus.exe",
    "assets/floor",
    "Claude",
    "Codex",
    "Gemini",
    "DeepSeek",
    "claude.exe",
    "codex.exe",
    "agy.exe",
    "DEEPSEEK_API_KEY",
    "config.json",
    "SmartScreen",
    "More info",
    "SHA256SUMS.txt",
    "static",
]

RELEASING_TOKENS = [
    "git tag v0.1.0",
    "git push origin v0.1.0",
    "git push origin master",
    "https://github.com/Iurikon/nexus/releases/latest/download/nexus-windows-x64.zip",
    "https://github.com/Iurikon/nexus/releases/latest/download/nexus.exe",
    "Visual Studio 17 2022",
    "Visual Studio 18 2026",
    "python -m unittest discover -s tests/release -v",
    "python scripts/package_release.py",
    "--cleanup-tag",
    "Workflow permissions",
    "GITHUB_TOKEN",
    "public",
    "SHA256SUMS.txt",
    "dumpbin /dependents",
]


def indent_of(line: str) -> int:
    return len(line) - len(line.lstrip(" "))


def strip_comments(text: str) -> str:
    """Drop full-line YAML/shell comments and trailing comments."""
    out = []
    for line in text.splitlines():
        if line.lstrip().startswith("#"):
            continue
        out.append(re.sub(r"\s+#.*$", "", line))
    return "\n".join(out)


def clean_scalar(value: str) -> str:
    value = value.strip()
    if " #" in value and not (value.startswith(("'", '"'))):
        value = value.split(" #", 1)[0].strip()
    if len(value) >= 2 and value[0] == value[-1] and value[0] in "'\"":
        value = value[1:-1]
    return value


def flatten_continuations(text: str) -> str:
    return re.sub(r"\\\s*\n\s*", " ", text)


def block_of(lines, start: int, base: int) -> str:
    out = [lines[start]]
    for line in lines[start + 1:]:
        stripped = line.strip()
        if stripped and not stripped.startswith("#") and indent_of(line) <= base:
            break
        out.append(line)
    return "\n".join(out)


def find_entry_block(text: str, key: str, base_indent=None):
    """Return (indent, block_text, inline_value) for a mapping key."""
    lines = text.splitlines()
    pattern = re.compile(rf"^['\"]?{re.escape(key)}['\"]?\s*:(.*)$")
    for index, line in enumerate(lines):
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        indent = indent_of(line)
        if base_indent is not None and indent != base_indent:
            continue
        match = pattern.match(stripped)
        if match:
            return indent, block_of(lines, index, indent), match.group(1).strip()
    return None


def mapping_children(block_text: str):
    """Return {key: (indent, block_text, inline_value)} for direct children."""
    lines = block_text.splitlines()
    if len(lines) < 2:
        return {}
    base = indent_of(lines[0])
    content = [
        (index, line)
        for index, line in enumerate(lines)
        if index > 0 and line.strip() and not line.lstrip().startswith("#")
    ]
    deeper = [indent_of(line) for _, line in content if indent_of(line) > base]
    if not deeper:
        return {}
    child_indent = min(deeper)
    result = {}
    for pos, (index, line) in enumerate(content):
        if indent_of(line) != child_indent:
            continue
        stripped = line.strip()
        if stripped.startswith("-"):
            continue
        match = re.match(r"^['\"]?([A-Za-z0-9_.-]+)['\"]?\s*:(.*)$", stripped)
        if not match:
            continue
        end = len(lines)
        for next_index, next_line in content[pos + 1:]:
            if indent_of(next_line) <= child_indent:
                end = next_index
                break
        key = match.group(1)
        result[key] = (
            child_indent,
            "\n".join(lines[index:end]),
            match.group(2).strip(),
        )
    return result


def mapping_values(node) -> dict:
    _indent, block, inline = node
    inline = clean_scalar(inline)
    if inline.startswith("{") and inline.endswith("}"):
        values = {}
        for part in inline[1:-1].split(","):
            if ":" in part:
                key, value = part.split(":", 1)
                values[clean_scalar(key)] = clean_scalar(value)
        return values
    children = mapping_children(block)
    return {key: clean_scalar(value[2]) for key, value in children.items()}


def list_values(node) -> list:
    _indent, block, inline = node
    inline = clean_scalar(inline)
    if inline:
        if inline.startswith("[") and inline.endswith("]"):
            return [
                clean_scalar(part)
                for part in inline[1:-1].split(",")
                if part.strip()
            ]
        return [inline]
    values = []
    prop_indent = None
    for line in block.splitlines()[1:]:
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        if prop_indent is None:
            prop_indent = indent_of(line)
        if indent_of(line) == prop_indent and stripped.startswith("-"):
            values.append(clean_scalar(stripped[1:]))
    return values


def parse_steps(job_block: str) -> list:
    lines = job_block.splitlines()
    if not lines:
        return []
    base = indent_of(lines[0])
    content = [
        (index, line)
        for index, line in enumerate(lines)
        if index > 0 and line.strip() and not line.lstrip().startswith("#")
    ]
    deeper = [indent_of(line) for _, line in content if indent_of(line) > base]
    if not deeper:
        return []
    child_indent = min(deeper)
    steps_header = None
    for index, line in content:
        if indent_of(line) == child_indent and re.match(
            r"^['\"]?steps['\"]?\s*:", line.strip()
        ):
            steps_header = index
            break
    if steps_header is None:
        return []
    item_indent = None
    for index, line in content:
        if index <= steps_header:
            continue
        if indent_of(line) <= child_indent:
            break
        if line.strip().startswith("-"):
            if item_indent is None or indent_of(line) < item_indent:
                item_indent = indent_of(line)
    if item_indent is None:
        return []
    starts = []
    for index, line in content:
        if index <= steps_header:
            continue
        if indent_of(line) <= child_indent:
            break
        if indent_of(line) == item_indent and line.strip().startswith("-"):
            starts.append(index)
    steps = []
    for position, start in enumerate(starts):
        if position + 1 < len(starts):
            end = starts[position + 1]
        else:
            end = len(lines)
            for index, line in content:
                if index > start and indent_of(line) <= child_indent:
                    end = index
                    break
        steps.append("\n".join(lines[start:end]))
    return steps


def step_scalar(step_text: str, field: str):
    lines = step_text.splitlines()
    if not lines:
        return None
    pattern = re.compile(rf"^['\"]?{re.escape(field)}['\"]?\s*:(.*)$")
    first = lines[0].strip()
    if first.startswith("-"):
        first = first[1:].strip()
    match = pattern.match(first)
    if match:
        return clean_scalar(match.group(1))
    prop_indent = None
    for line in lines[1:]:
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        prop_indent = indent_of(line)
        break
    if prop_indent is None:
        return None
    for line in lines[1:]:
        if indent_of(line) != prop_indent:
            continue
        match = pattern.match(line.strip())
        if match:
            return clean_scalar(match.group(1))
    return None


class WorkflowContractTests(unittest.TestCase):
    maxDiff = None

    # -- helpers -----------------------------------------------------------

    def require_file(self, path: Path) -> Path:
        if not path.is_file():
            self.fail(f"required file is missing: {path}")
        return path

    def workflow_stripped(self) -> str:
        return strip_comments(self.require_file(WORKFLOW).read_text(encoding="utf-8"))

    def jobs(self, text: str) -> dict:
        node = find_entry_block(text, "jobs", 0)
        if node is None:
            self.fail("workflow has no top-level jobs: block")
        return mapping_children(node[1])

    def job(self, name: str, text: str):
        jobs = self.jobs(text)
        if name not in jobs:
            self.fail(f"workflow has no job {name!r}; jobs={sorted(jobs)}")
        return jobs[name]

    def job_steps(self, name: str) -> list:
        jobs = self.jobs(self.workflow_stripped())
        if name not in jobs:
            self.fail(f"workflow has no job {name!r}; jobs={sorted(jobs)}")
        return parse_steps(jobs[name][1])

    def find_step(self, steps: list, predicate, description: str):
        for index, step in enumerate(steps):
            if predicate(strip_comments(step)):
                return index, step
        self.fail(f"no workflow step found for: {description}")

    # -- W1: triggers ------------------------------------------------------

    def test_w1_triggers(self):
        text = self.workflow_stripped()
        self.assertNotIn("pull_request_target", text)
        on_node = find_entry_block(text, "on", 0)
        self.assertIsNotNone(on_node, "workflow must have a top-level on: block")
        events = mapping_children(on_node[1])
        self.assertEqual(
            set(events),
            {"push", "pull_request", "workflow_dispatch"},
            f"unexpected trigger set: {sorted(events)}",
        )
        push = mapping_children(events["push"][1])
        self.assertIn("branches", push, "push trigger must filter branches")
        self.assertIn("tags", push, "push trigger must filter tags")
        self.assertIn("master", list_values(push["branches"]))
        self.assertIn("v*", list_values(push["tags"]))
        pull_request = mapping_children(events["pull_request"][1])
        self.assertIn("branches", pull_request)
        self.assertIn("master", list_values(pull_request["branches"]))

    # -- W2: permissions and credentials -----------------------------------

    def test_w2_permissions_and_credentials(self):
        text = self.workflow_stripped()
        top_permissions = find_entry_block(text, "permissions", 0)
        self.assertIsNotNone(
            top_permissions, "workflow needs a top-level permissions: block"
        )
        self.assertEqual(
            mapping_values(top_permissions),
            {"contents": "read"},
            "top-level permissions must be contents: read only",
        )

        publish = self.job("publish", text)
        publish_children = mapping_children(publish[1])
        self.assertIn("permissions", publish_children)
        self.assertEqual(
            mapping_values(publish_children["permissions"]),
            {"contents": "write"},
            "publish permissions must be contents: write only",
        )
        writes = re.findall(r"contents\s*:\s*['\"]?write['\"]?", text)
        self.assertEqual(
            len(writes), 1, "only publish may request contents: write"
        )
        build_block = strip_comments(self.job("build", text)[1])
        self.assertNotRegex(build_block, r"contents\s*:\s*['\"]?write['\"]?")

        secret_refs = set(re.findall(r"secrets\.([A-Za-z0-9_]+)", text))
        self.assertEqual(
            secret_refs,
            {"GITHUB_TOKEN"},
            f"only secrets.GITHUB_TOKEN may be referenced; found {sorted(secret_refs)}",
        )
        self.assertNotRegex(
            text,
            r"\b(?:GH_PAT|PAT)\b",
            "workflow must not reference a PAT or GH_PAT",
        )

    # -- W3: build job commands, generator and ordering --------------------

    def test_w3_build_job_commands_and_order(self):
        text = self.workflow_stripped()
        build_children = mapping_children(self.job("build", text)[1])
        self.assertIn("runs-on", build_children)
        self.assertEqual(
            clean_scalar(build_children["runs-on"][2]), "windows-2022"
        )
        steps = parse_steps(self.job("build", text)[1])

        i_checkout, _ = self.find_step(
            steps,
            lambda s: re.search(r"uses\s*:\s*actions/checkout@v4\b", s),
            "actions/checkout@v4",
        )
        i_python, python_step = self.find_step(
            steps,
            lambda s: re.search(r"uses\s*:\s*actions/setup-python@v5\b", s),
            "actions/setup-python@v5",
        )
        self.assertRegex(
            strip_comments(python_step),
            r"python-version\s*:\s*['\"]?3\.x['\"]?",
        )
        i_tests, _ = self.find_step(
            steps,
            lambda s: re.search(
                r"python\s+-m\s+unittest\s+discover\s+-s\s+tests/release\s+-v",
                s,
            ),
            "offline unittest command",
        )
        i_configure, configure_step = self.find_step(
            steps,
            lambda s: re.search(r"cmake\s+-S\s+\.\s+-B\s+build", s),
            "cmake configure command",
        )
        i_build, build_step = self.find_step(
            steps,
            lambda s: re.search(r"cmake\s+--build\s+build", s),
            "cmake build command",
        )
        i_static, _ = self.find_step(
            steps,
            lambda s: re.search(r"dumpbin\s+/dependents", s),
            "static runtime verification step",
        )
        i_ctest, ctest_step = self.find_step(
            steps,
            lambda s: re.search(r"ctest\s+--test-dir\s+build\s+-C\s+Release", s),
            "ctest command",
        )
        i_package, package_step = self.find_step(
            steps,
            lambda s: re.search(r"scripts/package_release\.py", s),
            "package step",
        )
        i_upload, _ = self.find_step(
            steps,
            lambda s: re.search(r"uses\s*:\s*actions/upload-artifact@v4\b", s),
            "upload-artifact step",
        )

        self.assertLess(i_checkout, i_python)
        self.assertLess(i_python, i_tests)
        self.assertLess(
            i_tests, i_configure, "offline tests must run before cmake configure"
        )
        self.assertLess(i_configure, i_build)
        self.assertLess(i_build, i_static)
        self.assertLess(i_static, i_ctest)
        self.assertLess(i_ctest, i_package)
        self.assertLess(i_package, i_upload)

        configure = strip_comments(configure_step)
        self.assertRegex(
            configure, r"-G\s+['\"]Visual Studio 17 2022['\"]"
        )
        self.assertRegex(configure, r"-A\s+x64\b")
        self.assertRegex(configure, r"-DCMAKE_BUILD_TYPE=Release\b")

        build = strip_comments(build_step)
        self.assertRegex(build, r"--config\s+Release\b")
        self.assertRegex(build, r"--parallel\b")

        ctest = strip_comments(ctest_step)
        self.assertRegex(ctest, r"--output-on-failure\b")
        self.assertRegex(ctest, r"--no-tests=error\b")

        package = strip_comments(package_step)
        self.assertRegex(
            package,
            r"scripts/package_release\.py\s+--exe\s+build/Release/nexus\.exe"
            r"\s+--assets\s+assets/floor"
            r"\s+--readme\s+packaging/README\.txt"
            r"\s+--out\s+dist\b",
        )

        self.assertNotRegex(text, r"--preset\b", "CI must not use presets")
        self.assertNotIn("CMakePresets.json", text)

    # -- W4: artifact seam -------------------------------------------------

    def test_w4_artifact_seam(self):
        build_steps = self.job_steps("build")
        _, upload = self.find_step(
            build_steps,
            lambda s: re.search(r"uses\s*:\s*actions/upload-artifact@v4\b", s),
            "upload-artifact@v4 in build",
        )
        upload_clean = strip_comments(upload)
        self.assertRegex(upload_clean, r"name\s*:\s*['\"]?release-dist['\"]?")
        self.assertRegex(upload_clean, r"path\s*:\s*['\"]?dist/['\"]?")
        self.assertRegex(
            upload_clean, r"if-no-files-found\s*:\s*['\"]?error['\"]?"
        )

        publish_steps = self.job_steps("publish")
        _, download = self.find_step(
            publish_steps,
            lambda s: re.search(
                r"uses\s*:\s*actions/download-artifact@v4\b", s
            ),
            "download-artifact@v4 in publish",
        )
        download_clean = strip_comments(download)
        self.assertRegex(
            download_clean, r"name\s*:\s*['\"]?release-dist['\"]?"
        )
        self.assertRegex(download_clean, r"path\s*:\s*['\"]?dist/?['\"]?")

    # -- W5: publish gating ------------------------------------------------

    def test_w5_publish_gating(self):
        text = self.workflow_stripped()
        publish = self.job("publish", text)
        children = mapping_children(publish[1])
        self.assertIn("needs", children)
        self.assertIn("build", list_values(children["needs"]))
        self.assertIn("runs-on", children)
        self.assertEqual(
            clean_scalar(children["runs-on"][2]), "windows-2022"
        )
        self.assertIn("if", children)
        condition = clean_scalar(children["if"][2])
        condition = re.sub(r"^\$\{\{\s*|\s*\}\}$", "", condition)
        condition = condition.replace('"', "'")
        compact = re.sub(r"\s+", " ", condition).strip()
        compact = re.sub(r"\s*(&&|\|\||==|,|\(|\))\s*", r"\1", compact)
        self.assertEqual(
            compact,
            "github.event_name=='push'"
            "&&(github.ref=='refs/heads/master'"
            "||startsWith(github.ref,'refs/tags/v'))",
            "publish must be gated to push of master or v* tags only",
        )
        self.assertIn("permissions", children)
        self.assertEqual(
            mapping_values(children["permissions"]), {"contents": "write"}
        )

    # -- W6: release commands ----------------------------------------------

    def test_w6_publish_release_commands(self):
        text = self.workflow_stripped()
        publish = self.job("publish", text)
        children = mapping_children(publish[1])
        self.assertIn("env", children)
        env = mapping_values(children["env"])
        self.assertEqual(
            env.get("GH_TOKEN"),
            "${{ secrets.GITHUB_TOKEN }}",
            "publish env must set GH_TOKEN from secrets.GITHUB_TOKEN",
        )
        self.assertEqual(
            env.get("GH_REPO"),
            "${{ github.repository }}",
            "publish env must set GH_REPO from github.repository",
        )

        steps = parse_steps(publish[1])
        i_download, _ = self.find_step(
            steps,
            lambda s: re.search(
                r"uses\s*:\s*actions/download-artifact@v4\b", s
            ),
            "download-artifact step",
        )
        i_latest, latest = self.find_step(
            steps,
            lambda s: re.search(r"gh\s+release\s+delete\s+latest", s),
            "rolling latest release step",
        )
        i_version, version = self.find_step(
            steps,
            lambda s: re.search(r"--verify-tag", s),
            "versioned release step",
        )
        self.assertLess(i_download, i_latest)
        self.assertLess(i_download, i_version)

        latest_clean = flatten_continuations(strip_comments(latest))
        self.assertRegex(
            latest_clean,
            r"gh\s+release\s+delete\s+latest\s+--yes\s+--cleanup-tag\b",
        )
        self.assertRegex(
            latest_clean,
            r"gh\s+api\s+--method\s+DELETE\s+"
            r"['\"]?repos/\$\{GITHUB_REPOSITORY\}/git/refs/tags/latest['\"]?",
        )
        self.assertRegex(
            latest_clean,
            r"gh\s+release\s+create\s+latest\s+"
            r"dist/nexus\.exe\s+dist/nexus-windows-x64\.zip\s+dist/SHA256SUMS\.txt",
        )
        self.assertRegex(latest_clean, r"--target\b")
        self.assertEqual(step_scalar(latest, "shell"), "bash")
        latest_if = step_scalar(latest, "if") or ""
        self.assertRegex(
            latest_if, r"github\.ref\s*==\s*['\"]refs/heads/master['\"]"
        )

        version_clean = flatten_continuations(strip_comments(version))
        self.assertRegex(
            version_clean,
            r"gh\s+release\s+create\s+['\"]?\$\{?tag\}?['\"]?\s+"
            r"dist/nexus\.exe\s+dist/nexus-windows-x64\.zip\s+dist/SHA256SUMS\.txt",
        )
        self.assertRegex(version_clean, r"--verify-tag\b")
        self.assertNotIn(
            "--cleanup-tag",
            version_clean,
            "versioned releases must never delete the pushed tag",
        )
        self.assertRegex(
            version_clean,
            r"gh\s+release\s+upload\s+['\"]?\$\{?tag\}?['\"]?\s+"
            r"dist/nexus\.exe\s+dist/nexus-windows-x64\.zip\s+dist/SHA256SUMS\.txt"
            r"\s+--clobber\b",
        )
        self.assertEqual(step_scalar(version, "shell"), "bash")
        version_if = step_scalar(version, "if") or ""
        self.assertRegex(
            version_if,
            r"startsWith\(\s*github\.ref\s*,\s*['\"]refs/tags/v['\"]\s*\)",
        )

    # -- W7: concurrency ---------------------------------------------------

    def test_w7_concurrency(self):
        text = self.workflow_stripped()
        concurrency = find_entry_block(text, "concurrency", 0)
        self.assertIsNotNone(
            concurrency, "workflow needs top-level concurrency: block"
        )
        values = mapping_values(concurrency)
        self.assertIn("group", values)
        self.assertRegex(
            values["group"], r"^nexus-release-\$\{\{\s*github\.ref\s*\}\}$"
        )
        self.assertEqual(
            values.get("cancel-in-progress", "").lower(), "false"
        )

        publish = self.job("publish", text)
        publish_children = mapping_children(publish[1])
        self.assertIn(
            "concurrency",
            publish_children,
            "publish job needs its own concurrency block",
        )
        publish_values = mapping_values(publish_children["concurrency"])
        self.assertEqual(publish_values.get("group"), "nexus-publish")
        self.assertEqual(
            publish_values.get("cancel-in-progress", "").lower(), "false"
        )

    # -- W8: static MSVC runtime -------------------------------------------

    def test_w8_static_msvc_runtime(self):
        cmake = self.require_file(CMAKE).read_text(encoding="utf-8")
        runtime = re.search(
            r'(?m)^\s*set\(\s*CMAKE_MSVC_RUNTIME_LIBRARY\s+'
            r'"MultiThreaded\$<\$<CONFIG:Debug>:Debug>"\s*\)\s*$',
            cmake,
        )
        self.assertIsNotNone(
            runtime,
            'CMakeLists.txt must set CMAKE_MSVC_RUNTIME_LIBRARY to '
            '"MultiThreaded$<$<CONFIG:Debug>:Debug>"',
        )
        dependencies = re.search(
            r"(?m)^\s*include\(\s*cmake/dependencies\.cmake\s*\)", cmake
        )
        self.assertIsNotNone(
            dependencies,
            "CMakeLists.txt must include cmake/dependencies.cmake",
        )
        self.assertLess(
            runtime.start(),
            dependencies.start(),
            "static runtime must be set before include(cmake/dependencies.cmake)",
        )
        project = re.search(r"(?m)^\s*project\s*\(", cmake)
        self.assertIsNotNone(project, "CMakeLists.txt must call project()")
        self.assertLess(
            project.start(),
            runtime.start(),
            "static runtime must be set after project()",
        )

        steps = self.job_steps("build")
        _, static_step = self.find_step(
            steps,
            lambda s: re.search(r"dumpbin\s+/dependents", s),
            "static runtime verification step",
        )
        static_clean = strip_comments(static_step)
        self.assertRegex(static_clean, r"build[/\\]+Release[/\\]+nexus\.exe")
        self.assertIn("VCRUNTIME", static_clean)
        self.assertIn("MSVCP", static_clean)
        self.assertRegex(
            static_clean,
            r"\bthrow\b|\bexit\s+[1-9]",
            "the static runtime step must fail the job on a dynamic dependency",
        )

    # -- W9: .gitignore ----------------------------------------------------

    def test_w9_gitignore(self):
        text = self.require_file(GITIGNORE).read_text(encoding="utf-8")
        lines = {line.strip() for line in text.splitlines() if line.strip()}
        self.assertIn("dist/", lines)
        self.assertIn("build/", lines)
        self.assertIn(".deps/", lines)

    # -- W10: packaging/README.txt -----------------------------------------

    def test_w10_packaged_readme_tokens(self):
        data = self.require_file(PACKAGED_README).read_bytes()
        self.assertNotIn(
            b"\r", data, "packaging/README.txt must use LF line endings"
        )
        text = data.decode("utf-8")
        missing = [token for token in README_TOKENS if token not in text]
        self.assertEqual(
            missing, [], f"packaging/README.txt is missing tokens: {missing}"
        )

    # -- W11: docs/RELEASING.md --------------------------------------------

    def test_w11_releasing_doc_tokens(self):
        text = self.require_file(RELEASING_DOC).read_text(encoding="utf-8")
        missing = [token for token in RELEASING_TOKENS if token not in text]
        self.assertEqual(
            missing,
            [],
            f"docs/RELEASING.md is missing tokens: {missing}",
        )

    # -- W12: offline tests are offline ------------------------------------

    def test_w12_offline_tests_have_no_network_gh_or_secrets(self):
        test_files = sorted(TESTS_DIR.rglob("*.py"))
        self.assertTrue(test_files, f"no test files under {TESTS_DIR}")
        network_modules = {
            "urllib",
            "http",
            "socket",
            "requests",
            "ssl",
            "ftplib",
            "smtplib",
            "aiohttp",
            "httpx",
            "websocket",
            "websockets",
        }
        process_helpers = {
            "system",
            "popen",
            "execl",
            "execle",
            "execlp",
            "execv",
            "execve",
            "execvp",
            "spawnl",
            "spawnv",
            "spawnvp",
        }
        env_names = {"environ", "getenv", "putenv"}
        gh_command = re.compile(r"^\s*gh(?:\.exe)?(?:\s|$)")
        provider_key = re.compile(r"\bsk-[A-Za-z0-9_-]{6,}")

        for path in test_files:
            source = path.read_text(encoding="utf-8")
            tree = ast.parse(source, filename=str(path))
            imported = set()
            for node in ast.walk(tree):
                if isinstance(node, ast.Import):
                    for alias in node.names:
                        imported.add(alias.name.split(".")[0])
                elif isinstance(node, ast.ImportFrom):
                    if node.module:
                        imported.add(node.module.split(".")[0])
            bad_imports = imported & network_modules
            self.assertFalse(
                bad_imports,
                f"{path.name} imports network modules: {sorted(bad_imports)}",
            )
            for node in ast.walk(tree):
                if isinstance(node, ast.Name) and node.id in env_names:
                    self.fail(
                        f"{path.name} must not read environment variables ({node.id})"
                    )
                if isinstance(node, ast.Attribute) and node.attr in env_names:
                    self.fail(
                        f"{path.name} must not read environment variables ({node.attr})"
                    )
                if isinstance(node, ast.ImportFrom) and node.module == "os":
                    leaked = {
                        alias.name
                        for alias in node.names
                        if alias.name in env_names
                    }
                    self.assertFalse(
                        leaked,
                        f"{path.name} imports environment helpers: {sorted(leaked)}",
                    )
                if isinstance(node, ast.Call):
                    func = node.func
                    if isinstance(func, ast.Attribute) and func.attr in process_helpers:
                        self.fail(
                            f"{path.name} must not call os.{func.attr}"
                        )
                    if isinstance(func, ast.Attribute) and func.attr in {
                        "run",
                        "Popen",
                        "call",
                        "check_call",
                        "check_output",
                    }:
                        for keyword in node.keywords:
                            if (
                                keyword.arg == "shell"
                                and isinstance(keyword.value, ast.Constant)
                                and keyword.value.value is True
                            ):
                                self.fail(
                                    f"{path.name} must not use shell=True"
                                )
                        for sub in ast.walk(node):
                            if (
                                isinstance(sub, ast.Constant)
                                and isinstance(sub.value, str)
                                and gh_command.match(sub.value)
                            ):
                                self.fail(
                                    f"{path.name} invokes gh: {sub.value!r}"
                                )
            match = provider_key.search(source)
            self.assertIsNone(
                match,
                f"{path.name} contains a provider-key-like literal: {match.group(0)!r}"
                if match
                else "",
            )


if __name__ == "__main__":
    unittest.main()
