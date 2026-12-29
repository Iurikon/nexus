"""Static contract tests for the release pipeline (design checks B1-B4, B10 and release-pipeline.md).

The workflow, CMakeLists.txt, docs and ignore file are parsed as text with the
Python standard library only (no PyYAML, no GitHub calls). Expected values and
tokens come from docs/design/releases-ports-scores.md section 2 and
docs/design/release-pipeline.md sections 4, 6 and 7.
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
PIPELINE_DESIGN_DOC = REPO_ROOT / "docs" / "design" / "release-pipeline.md"
TESTS_DIR = Path(__file__).resolve().parent

EXPECTED_JOBS = {
    "version",
    "windows",
    "macos",
    "debian",
    "fedora",
    "arch",
    "publish",
}

README_TOKENS = [
    "Windows 10",
    "Windows 11",
    "nexus.exe",
    "assets/floor",
    "Claude",
    "Codex",
    "DeepSeek",
    "claude.exe",
    "codex.exe",
    "DEEPSEEK_API_KEY",
    "config.json",
    "SmartScreen",
    "More info",
    "SHA256SUMS.txt",
    "static",
]

RELEASING_TOKENS = [
    "vMAJOR.MINOR.PATCH",
    "git push origin master",
    "git tag v0.0.3",
    "git push origin v0.0.3",
    "NEXUS_VERSION",
    "Visual Studio 17 2022",
    "Visual Studio 18 2026",
    "python -m unittest discover -s tests/release -v",
    "python scripts/package_release.py windows",
    "GITHUB_TOKEN",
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


def step_run_body(step_text: str) -> str:
    """Return the text of a step's run: field (inline or block scalar), or ''."""
    lines = step_text.splitlines()
    if not lines:
        return ""
    pattern = re.compile(r"^['\"]?run['\"]?\s*:(.*)$")
    first = lines[0].strip()
    if first.startswith("-"):
        first = first[1:].strip()
    first_match = pattern.match(first)
    if first_match:
        rest = first_match.group(1).strip()
        if rest and rest[0] not in "|>":
            return rest
        return "\n".join(lines[1:])
    prop_indent = None
    for line in lines[1:]:
        stripped = line.strip()
        if not stripped or stripped.startswith("#"):
            continue
        prop_indent = indent_of(line)
        break
    if prop_indent is None:
        return ""
    for index, line in enumerate(lines[1:], start=1):
        if indent_of(line) != prop_indent:
            continue
        match = pattern.match(line.strip())
        if match:
            rest = match.group(1).strip()
            if rest and rest[0] not in "|>":
                return rest
            body = []
            for sub in lines[index + 1:]:
                if sub.strip() and indent_of(sub) <= prop_indent:
                    break
                body.append(sub)
            return "\n".join(body)
    return ""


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
        return parse_steps(self.job(name, self.workflow_stripped())[1])

    def find_step(self, steps: list, predicate, description: str):
        for index, step in enumerate(steps):
            if predicate(strip_comments(step)):
                return index, step
        self.fail(f"no workflow step found for: {description}")

    # -- B1: triggers and forbidden tokens ---------------------------------

    def test_b1_triggers_and_no_rolling_release(self):
        text = self.workflow_stripped()
        on_node = find_entry_block(text, "on", 0)
        self.assertIsNotNone(on_node, "workflow must have a top-level on: block")
        events = mapping_children(on_node[1])
        self.assertEqual(
            set(events),
            {"push"},
            f"unexpected trigger set: {sorted(events)}",
        )
        push = mapping_children(events["push"][1])
        self.assertEqual(
            set(push),
            {"tags"},
            f"push trigger must only filter tags; found {sorted(push)}",
        )
        self.assertEqual(
            list_values(push["tags"]),
            ["v[0-9]+.[0-9]+.[0-9]+"],
            "push tags must match vMAJOR.MINOR.PATCH",
        )
        for forbidden in (
            "workflow_dispatch",
            "branches:",
            "pull_request",
            "release delete",
            "--cleanup-tag",
            "cmake --preset",
            "CMakePresets.json",
        ):
            self.assertNotIn(
                forbidden,
                text,
                f"workflow must not contain {forbidden!r}",
            )

    # -- B2: jobs, publish needs and gating --------------------------------

    def test_b2_jobs_and_publish_gating(self):
        text = self.workflow_stripped()
        jobs = self.jobs(text)
        self.assertEqual(
            set(jobs),
            EXPECTED_JOBS,
            f"expected exactly the seven jobs {sorted(EXPECTED_JOBS)}; got {sorted(jobs)}",
        )

        publish = jobs["publish"]
        children = mapping_children(publish[1])
        self.assertIn("needs", children)
        self.assertEqual(
            set(list_values(children["needs"])),
            EXPECTED_JOBS - {"publish"},
            "publish must wait for all six platform/version jobs",
        )
        self.assertNotIn(
            "if",
            children,
            "publish must not have an if condition that could skip it",
        )

        # Publish downloads all platform artifacts, runs collect, and publishes once.
        steps = parse_steps(publish[1])
        i_download, download = self.find_step(
            steps,
            lambda s: re.search(r"uses\s*:\s*actions/download-artifact@v8\b", s),
            "actions/download-artifact@v8 in publish",
        )
        self.assertRegex(download, r"pattern\s*:\s*['\"]?nexus-\*['\"]?")
        self.assertRegex(download, r"merge-multiple\s*:\s*true\b")

        i_collect, collect_step = self.find_step(
            steps,
            lambda s: re.search(r"scripts/package_release\.py\s+collect\b", s),
            "package_release.py collect step in publish",
        )
        self.assertRegex(collect_step, r"--in\s+packages\b")
        self.assertRegex(collect_step, r"--version\s+\"?\$VERSION\"?\b")
        self.assertRegex(collect_step, r"--out\s+dist\b")

        i_release, release_step = self.find_step(
            steps,
            lambda s: re.search(r"gh\s+release\s+create\b", s),
            "gh release create step in publish",
        )
        release_clean = flatten_continuations(strip_comments(release_step))
        self.assertRegex(release_clean, r'gh\s+release\s+view\s+"\$GITHUB_REF_NAME"')
        self.assertRegex(
            release_clean,
            r'gh\s+release\s+upload\s+"\$GITHUB_REF_NAME"\s+dist/\*\s+--clobber\b',
        )
        self.assertRegex(
            release_clean, r'gh\s+release\s+create\s+"\$GITHUB_REF_NAME"\s'
        )
        self.assertNotRegex(
            release_clean,
            r'gh\s+release\s+(?:view|upload|create)\s+"?\$VERSION"?\b',
            "gh release must use GITHUB_REF_NAME (tag with v), not plain VERSION",
        )
        self.assertRegex(release_clean, r"--verify-tag\b")
        self.assertRegex(release_clean, r"--latest\b")
        self.assertLess(i_download, i_collect)
        self.assertLess(i_collect, i_release)

    def test_version_job_checks_master_and_strips_v(self):
        steps = self.job_steps("version")
        i_checkout, checkout = self.find_step(
            steps,
            lambda s: re.search(r"uses\s*:\s*actions/checkout@v7\b", s),
            "actions/checkout@v7 in version job",
        )
        self.assertRegex(
            checkout,
            r"fetch-depth\s*:\s*0\b",
            "version job checkout must set fetch-depth: 0",
        )
        self.assertRegex(
            checkout,
            r"persist-credentials\s*:\s*false\b",
            "version job checkout must keep persist-credentials: false",
        )

        version_text = "\n".join(strip_comments(s) for s in steps)
        self.assertNotRegex(
            version_text,
            r"\bgit\s+fetch\b",
            "version job must not run git fetch after persist-credentials: false",
        )

        i_master, master_step = self.find_step(
            steps,
            lambda s: re.search(
                r"git\s+merge-base\s+--is-ancestor\s+HEAD\s+origin/master\b", s
            ),
            "master ancestry check in version job",
        )
        self.assertRegex(
            strip_comments(master_step),
            r"\bexit\s+[1-9]",
            "master ancestry check must fail with a non-zero exit",
        )

        i_ver, ver_step = self.find_step(
            steps,
            lambda s: re.search(r"scripts/package_release\.py\s+check-version\b", s),
            "check-version step in version job",
        )
        ver_body = step_run_body(strip_comments(ver_step))
        self.assertIn("GITHUB_REF_NAME", ver_body)
        self.assertRegex(
            ver_body,
            r"\$\{(?:tag|GITHUB_REF_NAME)#v\}",
            "version job must strip the leading v before check-version",
        )
        self.assertNotIn("version=0.0.0", ver_body)
        self.assertLess(i_checkout, i_master)
        self.assertLess(i_master, i_ver)

    # -- B3: permissions and secrets ---------------------------------------

    def test_b3_permissions_and_secrets(self):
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
            len(writes), 1, "contents: write must occur once, only in publish"
        )
        for name in EXPECTED_JOBS - {"publish"}:
            job_text = strip_comments(self.job(name, text)[1])
            self.assertNotRegex(
                job_text,
                r"contents\s*:\s*['\"]?write['\"]?",
                f"job {name} must not request contents: write",
            )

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

    # -- B4: containers, runners, shell injection guard --------------------

    def test_b4_containers_runners_and_no_expression_in_run(self):
        text = self.workflow_stripped()

        expected_runners = {
            "version": "ubuntu-24.04",
            "windows": "windows-2022",
            "macos": "${{ matrix.runner }}",
            "debian": "ubuntu-24.04",
            "fedora": "ubuntu-24.04",
            "arch": "ubuntu-24.04",
            "publish": "ubuntu-24.04",
        }
        for job_name, runner in expected_runners.items():
            children = mapping_children(self.job(job_name, text)[1])
            self.assertIn("runs-on", children, f"{job_name} needs runs-on")
            self.assertEqual(
                clean_scalar(children["runs-on"][2]),
                runner,
                f"{job_name} runs-on mismatch",
            )

        expected_containers = {
            "debian": "debian:13",
            "fedora": "fedora:44",
            "arch": "archlinux:base-devel",
        }
        for job_name, image in expected_containers.items():
            children = mapping_children(self.job(job_name, text)[1])
            self.assertIn("container", children, f"{job_name} needs container:")
            self.assertEqual(
                clean_scalar(children["container"][2]),
                image,
                f"{job_name} container mismatch",
            )

        # macOS matrix must include both arm64 (macos-26) and x64 (macos-26-intel).
        macos_block = strip_comments(self.job("macos", text)[1])
        self.assertRegex(macos_block, r"arch\s*:\s*['\"]?arm64['\"]?.*runner\s*:\s*['\"]?macos-26['\"]?")
        self.assertRegex(macos_block, r"arch\s*:\s*['\"]?x64['\"]?.*runner\s*:\s*['\"]?macos-26-intel['\"]?")

        # Version and ref names must reach shell only via env, never ${{ }} inside run:.
        for job_name, job_node in self.jobs(text).items():
            for idx, step in enumerate(parse_steps(job_node[1])):
                body = step_run_body(strip_comments(step))
                self.assertNotIn(
                    "${{ needs.version",
                    body,
                    f"{job_name} step {idx} interpolates needs.version inside run:",
                )
                self.assertNotIn(
                    "${{ github.ref_name",
                    body,
                    f"{job_name} step {idx} interpolates github.ref_name inside run:",
                )

        # Concurrency guarantees remain intact.
        concurrency = find_entry_block(text, "concurrency", 0)
        self.assertIsNotNone(concurrency)
        values = mapping_values(concurrency)
        self.assertRegex(
            values.get("group", ""), r"^nexus-release-\$\{\{\s*github\.ref\s*\}\}$"
        )
        self.assertEqual(values.get("cancel-in-progress", "").lower(), "false")

        publish_children = mapping_children(self.job("publish", text)[1])
        self.assertIn("concurrency", publish_children)
        publish_conc = mapping_values(publish_children["concurrency"])
        self.assertEqual(publish_conc.get("group"), "nexus-publish")
        self.assertEqual(publish_conc.get("cancel-in-progress", "").lower(), "false")

        # Offline tests run in the version job before any platform job starts.
        version_steps = self.job_steps("version")
        self.find_step(
            version_steps,
            lambda s: re.search(
                r"python3?\s+-m\s+unittest\s+discover\s+-s\s+tests/release\s+-v", s
            ),
            "offline release unittest in version job",
        )
        self.find_step(
            version_steps,
            lambda s: re.search(r"scripts/package_release\.py\s+check-version\b", s),
            "check-version in version job",
        )

    def test_debian_package_depends_on_both_font_packages(self):
        # Since Debian 13 the mono font is no longer in fonts-dejavu-core.
        text = (REPO_ROOT / "cmake" / "packaging.cmake").read_text(encoding="utf-8")
        depends = re.search(r'CPACK_DEBIAN_PACKAGE_DEPENDS\s+"([^"]*)"', text)
        self.assertIsNotNone(depends)
        names = [name.strip() for name in depends.group(1).split(",")]
        self.assertIn("fonts-dejavu-core", names)
        self.assertIn("fonts-dejavu-mono", names)

    def test_license_is_in_the_macos_and_linux_packages(self):
        _, mac_step = self.find_step(
            self.job_steps("macos"),
            lambda s: re.search(r"scripts/package_release\.py\s+macos\b", s),
            "macos package step",
        )
        self.assertRegex(mac_step, r"--license\s+LICENSE\s+--notices\s+THIRD-PARTY-LICENSES\.txt\b")
        text = (REPO_ROOT / "cmake" / "packaging.cmake").read_text(encoding="utf-8")
        for destination in (
            r"share/doc/nexus RENAME copyright\)",
        ):
            self.assertRegex(
                text,
                r'install\(FILES "\$\{PROJECT_SOURCE_DIR\}/LICENSE"\s+DESTINATION '
                + destination,
            )
        self.assertRegex(
            text,
            r'install\(FILES "\$\{PROJECT_SOURCE_DIR\}/LICENSE"\s+'
            r'"\$\{PROJECT_SOURCE_DIR\}/THIRD-PARTY-LICENSES\.txt"\s+'
            r"DESTINATION share/licenses/nexus\)",
        )

    def test_third_party_licenses_match_the_pinned_libraries(self):
        cmake = (REPO_ROOT / "cmake" / "dependencies.cmake").read_text(encoding="utf-8")
        notices = (REPO_ROOT / "THIRD-PARTY-LICENSES.txt").read_text(encoding="utf-8")
        titles = {
            "raylib": "raylib",
            "imgui": "Dear ImGui",
            "rlimgui": "rlImGui",
            "json": "JSON for Modern C++",
        }
        pinned = dict(re.findall(r'nexus_declare\((\w+)\s+"([^"]+)"', cmake))
        # doctest is only in the tests, which are not shipped.
        self.assertEqual(set(pinned), set(titles) | {"doctest"})
        for name, title in titles.items():
            with self.subTest(library=name):
                version = re.search(r"[0-9a-f]{40}|\d+(?:\.\d+)+", pinned[name])
                self.assertIsNotNone(version)
                self.assertRegex(
                    notices,
                    rf"(?m)^{re.escape(title)} {re.escape(version.group(0))}(?: |$)",
                )

    # -- Windows static MSVC runtime & package step ------------------------

    def test_windows_static_msvc_runtime_and_steps(self):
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
        self.assertIsNotNone(dependencies)
        self.assertLess(
            runtime.start(),
            dependencies.start(),
            "static runtime must be set before include(cmake/dependencies.cmake)",
        )
        project = re.search(r"(?m)^\s*project\s*\(", cmake)
        self.assertIsNotNone(project)
        self.assertLess(
            project.start(),
            runtime.start(),
            "static runtime must be set after project()",
        )

        steps = self.job_steps("windows")
        i_cfg, cfg = self.find_step(
            steps,
            lambda s: re.search(r"cmake\s+-S\s+\.\s+-B\s+build", s),
            "windows cmake configure",
        )
        self.assertRegex(cfg, r"-G\s+['\"]Visual Studio 17 2022['\"]")
        self.assertRegex(cfg, r"-A\s+x64\b")
        self.assertRegex(cfg, r'-DNEXUS_VERSION="\$VERSION"')

        i_build, _ = self.find_step(
            steps,
            lambda s: re.search(r"cmake\s+--build\s+build\s+--config\s+Release", s),
            "windows cmake build",
        )
        i_static, static_step = self.find_step(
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
            "the static runtime step must fail on a dynamic dependency",
        )

        i_ctest, ctest_step = self.find_step(
            steps,
            lambda s: re.search(r"ctest\s+--test-dir\s+build\s+-C\s+Release", s),
            "windows ctest step",
        )
        self.assertRegex(ctest_step, r"--output-on-failure\b")
        self.assertRegex(ctest_step, r"--no-tests=error\b")

        i_pkg, pkg_step = self.find_step(
            steps,
            lambda s: re.search(r"scripts/package_release\.py\s+windows\b", s),
            "windows package step",
        )
        self.assertRegex(pkg_step, r"--exe\s+build/Release/nexus\.exe\b")
        self.assertRegex(pkg_step, r"--assets\s+assets/floor\b")
        self.assertRegex(pkg_step, r"--themes\s+assets/themes\b")
        self.assertRegex(pkg_step, r"--readme\s+packaging/README\.txt\b")
        self.assertRegex(pkg_step, r"--license\s+LICENSE\s+--notices\s+THIRD-PARTY-LICENSES\.txt\b")
        self.assertRegex(pkg_step, r"--out\s+dist\b")

        i_upload, upload = self.find_step(
            steps,
            lambda s: re.search(r"uses\s*:\s*actions/upload-artifact@v7\b", s),
            "windows upload-artifact@v7",
        )
        self.assertRegex(upload, r"name\s*:\s*['\"]?nexus-windows['\"]?")
        self.assertLess(i_cfg, i_build)
        self.assertLess(i_build, i_static)
        self.assertLess(i_static, i_ctest)
        self.assertLess(i_ctest, i_pkg)
        self.assertLess(i_pkg, i_upload)

    def test_cpp_tests_report_but_never_gate(self):
        for job in ("windows", "macos", "debian", "fedora", "arch"):
            with self.subTest(job=job):
                steps = self.job_steps(job)
                i_app, app = self.find_step(
                    steps, lambda s: re.search(r"--target\s+nexus\b", s), f"{job} app build"
                )
                self.assertNotIn("continue-on-error", app)
                soft = [i for i, s in enumerate(steps) if "continue-on-error: true" in s]
                self.assertEqual(len(soft), 2, "only the two test steps may fail")
                self.assertRegex(steps[soft[0]], r"cmake\s+--build\s+build\b")
                self.assertRegex(steps[soft[1]], r"ctest\s+--test-dir\s+build\b")
                self.assertLess(i_app, soft[0])

    # -- B10: CMakeLists.txt version block ---------------------------------

    def test_b10_cmake_version_block(self):
        cmake = self.require_file(CMAKE).read_text(encoding="utf-8")
        set_ver = re.search(
            r'(?m)^\s*set\(\s*NEXUS_VERSION\s+"0\.0\.0"\s+CACHE\s+STRING\b',
            cmake,
        )
        self.assertIsNotNone(
            set_ver,
            'CMakeLists.txt must define NEXUS_VERSION "0.0.0" CACHE STRING',
        )
        guard = re.search(
            r'(?m)^\s*if\(\s*NOT\s+NEXUS_VERSION\s+MATCHES\s+'
            r'"\^\(0\|\[1-9\]\[0-9\]\*\)\\\\\.\(0\|\[1-9\]\[0-9\]\*\)\\\\\.\(0\|\[1-9\]\[0-9\]\*\)\$"\s*\)',
            cmake,
        )
        self.assertIsNotNone(
            guard,
            "CMakeLists.txt must validate NEXUS_VERSION as MAJOR.MINOR.PATCH",
        )
        proj = re.search(
            r"(?m)^\s*project\(\s*nexus\s+VERSION\s+\$\{NEXUS_VERSION\}\s+LANGUAGES\s+C\s+CXX\s*\)",
            cmake,
        )
        self.assertIsNotNone(
            proj,
            "CMakeLists.txt must call project(nexus VERSION ${NEXUS_VERSION} LANGUAGES C CXX)",
        )
        self.assertLess(set_ver.start(), guard.start())
        self.assertLess(guard.start(), proj.start())

    # -- .gitignore, packaging/README.txt, docs/RELEASING.md ---------------

    def test_gitignore(self):
        text = self.require_file(GITIGNORE).read_text(encoding="utf-8")
        lines = {line.strip() for line in text.splitlines() if line.strip()}
        for entry in ("dist/", "build/", ".deps/", "__pycache__/"):
            self.assertIn(entry, lines, f".gitignore must ignore {entry}")

    def test_packaged_readme_tokens(self):
        data = self.require_file(PACKAGED_README).read_bytes()
        self.assertNotIn(
            b"\r", data, "packaging/README.txt must use LF line endings"
        )
        text = data.decode("utf-8")
        missing = [token for token in README_TOKENS if token not in text]
        self.assertEqual(
            missing, [], f"packaging/README.txt is missing tokens: {missing}"
        )

    def test_releasing_doc_tokens(self):
        text = self.require_file(RELEASING_DOC).read_text(encoding="utf-8")
        missing = [token for token in RELEASING_TOKENS if token not in text]
        self.assertEqual(
            missing, [], f"docs/RELEASING.md is missing tokens: {missing}"
        )
        self.assertNotIn("workflow_dispatch", text)
        self.assertNotRegex(text, r"git\s+tag\s+[0-9]")
        self.assertNotRegex(text, r"git\s+push\s+origin\s+[0-9]")

        design_text = self.require_file(PIPELINE_DESIGN_DOC).read_text(
            encoding="utf-8"
        )
        self.assertNotIn("workflow_dispatch", design_text)
        self.assertNotRegex(design_text, r"without\s+`?v`?")
        self.assertNotRegex(design_text, r"git\s+tag\s+0\.0\.1")

    # -- Offline test guard ------------------------------------------------

    def test_offline_tests_have_no_network_gh_or_secrets(self):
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
                        self.fail(f"{path.name} must not call os.{func.attr}")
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
                                self.fail(f"{path.name} must not use shell=True")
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
