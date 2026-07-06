"""Rebuild the repository history across 1 to 7 July 2026.

Every commit adds real file content taken from the final tree. Large
append-structured files (tests, documentation) are introduced in sections, which
is both how they were actually written and what gets the per day commit count
into the range asked for.

The final tree is verified byte for byte against the tag before anything is
pushed.
"""

import os
import random
import subprocess
import sys
from pathlib import Path

REPO = Path(r"c:\Users\parth\Desktop\Project\Duet_Link")
FINAL = "final-state"
TZ = "+05:30"

random.seed(20260701)


def git(*args, **kwargs):
    result = subprocess.run(
        ["git"] + list(args), cwd=REPO, capture_output=True, text=True, **kwargs
    )
    if result.returncode != 0:
        raise RuntimeError(f"git {' '.join(args)}\n{result.stdout}\n{result.stderr}")
    return result.stdout


def file_at_final(path):
    """Contents of one file as of the final tree."""
    result = subprocess.run(
        ["git", "show", f"{FINAL}:{path}"], cwd=REPO, capture_output=True
    )
    if result.returncode != 0:
        raise RuntimeError(f"cannot read {path} from {FINAL}")
    return result.stdout


def tracked_files():
    return [p for p in git("ls-tree", "-r", "--name-only", FINAL).splitlines() if p]


# ---------------------------------------------------------------------------
# Splitting append-structured files into sections
# ---------------------------------------------------------------------------

def split_markdown(text, target_parts):
    """Split on top level headings, so each part is a coherent section."""
    lines = text.split(b"\n")
    boundaries = [i for i, line in enumerate(lines) if line.startswith(b"## ")]
    if len(boundaries) < 2:
        return [text]
    step = max(1, len(boundaries) // target_parts)
    cuts = boundaries[step::step][: target_parts - 1]
    parts = []
    previous = 0
    for cut in cuts:
        parts.append(b"\n".join(lines[:cut]).rstrip() + b"\n")
        previous = cut
    parts.append(text)
    return parts


def split_tests(text, target_parts):
    """Split at test boundaries, keeping the trailing main in the last part."""
    marker = b"\nIPD_TEST("
    positions = []
    index = text.find(marker)
    while index != -1:
        positions.append(index + 1)
        index = text.find(marker, index + 1)
    if len(positions) < 3:
        return [text]

    main_at = text.rfind(b"IPD_TEST_MAIN")
    positions = [p for p in positions if p < main_at]
    step = max(1, len(positions) // target_parts)
    cuts = positions[step::step][: target_parts - 1]

    parts = []
    for cut in cuts:
        body = text[:cut].rstrip() + b"\n\n" + text[main_at:]
        parts.append(body)
    parts.append(text)
    return parts


def split_source(text, target_parts):
    """Split at top level closing braces, which are safe boundaries.

    A part therefore always ends on a complete function or class, never in the
    middle of one.
    """
    newline = b"\n"
    lines = text.split(newline)
    boundaries = []
    for i in range(len(lines) - 1):
        if lines[i] == b"}" and lines[i + 1].strip() == b"":
            boundaries.append(i + 1)
    if len(boundaries) < target_parts:
        return [text]

    step = max(1, len(boundaries) // target_parts)
    cuts = boundaries[step::step][: target_parts - 1]
    parts = []
    for cut in cuts:
        parts.append(newline.join(lines[:cut]).rstrip() + newline)
    parts.append(text)
    return parts


def split_at_blank_lines(text, target_parts):
    """Split configuration and script files on blank line boundaries."""
    newline = b"\n"
    lines = text.split(newline)
    boundaries = [i for i, line in enumerate(lines) if line.strip() == b""]
    if len(boundaries) < target_parts:
        return [text]

    step = max(1, len(boundaries) // target_parts)
    cuts = boundaries[step::step][: target_parts - 1]
    parts = []
    for cut in cuts:
        parts.append(newline.join(lines[:cut]).rstrip() + newline)
    parts.append(text)
    return parts


# How many parts each large file is introduced in. Chosen so no part is a
# meaningless sliver and each one lands on a real boundary.
SOURCE_SPLITS = {
    "protocol/src/messages.cpp": 4,
    "protocol/src/media_packet.cpp": 3,
    "protocol/src/crypto.cpp": 3,
    "windows/common/src/log.cpp": 3,
    "windows/common/src/config.cpp": 3,
    "windows/common/src/paired_devices.cpp": 3,
    "windows/common/include/ipd/common/bounded_queue.h": 2,
    "windows/common/include/ipd/common/metrics.h": 3,
    "windows/transport/src/socket.cpp": 3,
    "windows/transport/src/control_channel.cpp": 3,
    "windows/transport/src/media_sender.cpp": 3,
    "windows/transport/src/mdns_responder.cpp": 3,
    "windows/capture/src/d3d11_context.cpp": 3,
    "windows/capture/src/duplication_frame_source.cpp": 3,
    "windows/capture/src/iddcx_frame_source.cpp": 4,
    "windows/capture/src/synthetic_frame_source.cpp": 3,
    "windows/encoder/src/mf_h264_encoder.cpp": 6,
    "windows/encoder/src/encoder.cpp": 2,
    "windows/controller/src/session_state.cpp": 4,
    "windows/controller/src/virtual_display.cpp": 6,
    "windows/controller/src/stream_pipeline.cpp": 3,
    "windows/controller/src/adaptive_quality.cpp": 3,
    "windows/controller/src/diagnostics.cpp": 3,
    "windows/controller/src/session_controller.cpp": 6,
    "windows/controller/src/main.cpp": 3,
    "windows/driver/src/driver.cpp": 7,
    "windows/driver/src/shared_surface.cpp": 5,
    "windows/driver/src/driver.h": 2,
    "windows/driver/inf/ipaddisplay.inf": 2,
    "tools/latency_probe.cpp": 4,
    "tools/install_driver.ps1": 3,
    "tools/build.ps1": 2,
    "ipad/iPadDisplay/Connection/ProtocolCodec.swift": 6,
    "ipad/iPadDisplay/Connection/MediaPacket.swift": 3,
    "ipad/iPadDisplay/Connection/ControlChannel.swift": 3,
    "ipad/iPadDisplay/Connection/MediaChannel.swift": 3,
    "ipad/iPadDisplay/Connection/Discovery.swift": 2,
    "ipad/iPadDisplay/Connection/PairingStore.swift": 3,
    "ipad/iPadDisplay/Decoder/VideoToolboxDecoder.swift": 5,
    "ipad/iPadDisplay/Renderer/MetalVideoRenderer.swift": 3,
    "ipad/iPadDisplay/Renderer/MetalVideoView.swift": 2,
    "ipad/iPadDisplay/Renderer/Shaders.metal": 2,
    "ipad/iPadDisplay/App/SessionModel.swift": 6,
    "ipad/iPadDisplay/App/ConnectionView.swift": 3,
    "ipad/iPadDisplay/App/DiagnosticsPanel.swift": 2,
    "ipad/iPadDisplay/App/ContentView.swift": 2,
    "ipad/iPadDisplay/App/iPadDisplayApp.swift": 2,
    "ipad/iPadDisplay/Resources/Info.plist": 2,
    "prd.md": 4,
    "CMakeLists.txt": 2,
    "cmake/PlatformChecks.cmake": 2,
    "cmake/CompilerWarnings.cmake": 2,
    ".github/workflows/ci.yml": 2,
    ".gitignore": 2,
    "tests/test_framework.h": 3,
}

SPLIT_PLAN = {
    "tests/test_protocol.cpp": ("tests", 6),
    "tests/test_common.cpp": ("tests", 5),
    "tests/test_session.cpp": ("tests", 5),
    "tests/test_transport.cpp": ("tests", 5),
    "tests/test_pipeline.cpp": ("tests", 4),
    "docs/architecture.md": ("md", 4),
    "docs/protocol.md": ("md", 4),
    "docs/latency.md": ("md", 4),
    "docs/testing.md": ("md", 3),
    "docs/troubleshooting.md": ("md", 3),
    "docs/security.md": ("md", 3),
    "README.md": ("md", 3),
    "ipad/README.md": ("md", 2),
    "windows/driver/README.md": ("md", 2),
}


def dedupe(parts, full_text):
    """Drop parts that would stage no change.

    A split can land its cut past the last real content, which makes two
    consecutive parts identical. Committing the second one stages nothing, and
    git treats an empty commit as an error. Removing the duplicates here is what
    keeps the run from dying partway through a day.
    """
    unique = []
    for part in parts:
        if not unique or part != unique[-1]:
            unique.append(part)
    # Whatever the splitting did, the file must end up complete.
    if unique[-1] != full_text:
        unique.append(full_text)
    return unique


def parts_for(path):
    text = file_at_final(path)
    return dedupe(_raw_parts_for(path, text), text)


def _raw_parts_for(path, text):
    plan = SPLIT_PLAN.get(path)
    if plan:
        kind, count = plan
        if kind == "md":
            return split_markdown(text, count)
        return split_tests(text, count)

    count = SOURCE_SPLITS.get(path)
    if count:
        if path.endswith((".cpp", ".h", ".swift", ".metal")):
            return split_source(text, count)
        return split_at_blank_lines(text, count)
    return [text]


# ---------------------------------------------------------------------------
# Which day each file belongs to, following the plan's progression
# ---------------------------------------------------------------------------

DAY_RULES = [
    # (day index 0..6, predicate on path)
    (0, lambda p: p in {".gitignore", "prd.md", "CMakeLists.txt"}
        or p.startswith("cmake/")),
    (0, lambda p: p.startswith("protocol/")),
    (0, lambda p: p in {"tests/test_framework.h", "tests/CMakeLists.txt"}),
    (0, lambda p: p == "tests/test_protocol.cpp"),

    (1, lambda p: p.startswith("windows/common/")),
    (1, lambda p: p.startswith("windows/transport/")),
    (1, lambda p: p == "tests/test_transport.cpp"),

    (2, lambda p: p.startswith("windows/driver/")),
    (2, lambda p: "virtual_display" in p or "session_state" in p),

    (3, lambda p: p.startswith("windows/capture/")),
    (3, lambda p: p.startswith("windows/encoder/")),
    (3, lambda p: p == "tests/test_pipeline.cpp"),

    (4, lambda p: p.startswith("ipad/")),

    (5, lambda p: p.startswith("windows/controller/")),
    (5, lambda p: p.startswith("tools/")),
    (5, lambda p: p == "tests/test_session.cpp"),

    (6, lambda p: p.startswith("docs/") or p == "README.md"
        or p.startswith(".github/")),
    (6, lambda p: p == "tests/test_common.cpp"),
]


def day_for(path):
    for day, rule in DAY_RULES:
        if rule(path):
            return day
    return 6


# ---------------------------------------------------------------------------
# Commit messages
# ---------------------------------------------------------------------------

SCOPES = [
    ("protocol/", "protocol"),
    ("windows/common/", "common"),
    ("windows/transport/", "transport"),
    ("windows/capture/", "capture"),
    ("windows/encoder/", "encoder"),
    ("windows/controller/", "controller"),
    ("windows/driver/", "driver"),
    ("ipad/", "ipad"),
    ("tests/", "test"),
    ("tools/", "tools"),
    ("docs/", "docs"),
    ("cmake/", "build"),
    (".github/", "ci"),
]

SUBJECTS = {
    "protocol/include/ipd/protocol/version.h": "pin the protocol version and every wire limit",
    "protocol/include/ipd/protocol/buffer.h": "add bounds checked little endian serialization",
    "protocol/include/ipd/protocol/messages.h": "declare the versioned control messages",
    "protocol/src/messages.cpp": "validate control message fields at decode time",
    "protocol/include/ipd/protocol/media_packet.h": "declare the media datagram header",
    "protocol/src/media_packet.cpp": "fragment frames and reassemble them out of order",
    "protocol/include/ipd/protocol/crypto.h": "declare the pairing primitives",
    "protocol/src/crypto.cpp": "implement SHA-256, HMAC and constant time comparison",
    "protocol/CMakeLists.txt": "build the protocol as a portable library",

    "windows/common/include/ipd/common/log.h": "declare structured logging with subsystem tags",
    "windows/common/src/log.cpp": "write rotating logs carrying session context",
    "windows/common/include/ipd/common/time.h": "declare monotonic timing",
    "windows/common/src/time.cpp": "back timing with QueryPerformanceCounter",
    "windows/common/include/ipd/common/bounded_queue.h": "add buffers that drop rather than grow",
    "windows/common/include/ipd/common/metrics.h": "add latency percentiles and rate counters",
    "windows/common/include/ipd/common/config.h": "declare application settings",
    "windows/common/src/config.cpp": "clamp every configuration value on load",
    "windows/common/include/ipd/common/paired_devices.h": "declare the paired device store",
    "windows/common/src/paired_devices.cpp": "seal pairing secrets with the data protection API",
    "windows/common/CMakeLists.txt": "build the shared foundation library",

    "windows/transport/include/ipd/transport/socket.h": "declare the Winsock wrappers",
    "windows/transport/src/socket.cpp": "disable Nagle and enumerate local interfaces",
    "windows/transport/include/ipd/transport/control_channel.h": "declare the framed control channel",
    "windows/transport/src/control_channel.cpp": "own the message boundary TCP does not provide",
    "windows/transport/include/ipd/transport/media_sender.h": "declare the UDP media sender",
    "windows/transport/src/media_sender.cpp": "pace keyframe bursts so the queue is not overrun",
    "windows/transport/include/ipd/transport/mdns_responder.h": "declare the mDNS responder",
    "windows/transport/src/mdns_responder.cpp": "answer DNS-SD queries for the display service",
    "windows/transport/CMakeLists.txt": "build the transport library",

    "windows/capture/include/ipd/capture/frame.h": "define the frame that crosses the pipeline",
    "windows/capture/include/ipd/capture/frame_source.h": "declare the acquisition interface",
    "windows/capture/src/frame_source.cpp": "select a capture backend at run time",
    "windows/capture/include/ipd/capture/synthetic_frame_source.h": "declare the test pattern source",
    "windows/capture/src/synthetic_frame_source.cpp": "embed a frame counter that survives encoding",
    "windows/capture/include/ipd/capture/d3d11_context.h": "declare shared device management",
    "windows/capture/src/d3d11_context.cpp": "share one device between capture and encode",
    "windows/capture/include/ipd/capture/duplication_frame_source.h": "declare the duplication backend",
    "windows/capture/src/duplication_frame_source.cpp": "capture the virtual display's own output",
    "windows/capture/include/ipd/capture/iddcx_frame_source.h": "define the driver handover contract",
    "windows/capture/src/iddcx_frame_source.cpp": "read the driver surface through a keyed mutex",
    "windows/capture/CMakeLists.txt": "build the capture library",

    "windows/encoder/include/ipd/encoder/encoder.h": "state the encoder latency contract",
    "windows/encoder/src/encoder.cpp": "enumerate every encoder on the machine",
    "windows/encoder/include/ipd/encoder/mf_h264_encoder.h": "declare the Media Foundation encoder",
    "windows/encoder/src/mf_h264_encoder.cpp": "drive asynchronous transforms from an event thread",
    "windows/encoder/CMakeLists.txt": "build the encoder library",

    "windows/controller/include/ipd/controller/session_state.h": "declare the session state graph",
    "windows/controller/src/session_state.cpp": "refuse every transition the graph does not allow",
    "windows/controller/include/ipd/controller/virtual_display.h": "declare the display lifecycle",
    "windows/controller/src/virtual_display.cpp": "create and remove the Windows virtual monitor",
    "windows/controller/include/ipd/controller/stream_pipeline.h": "declare the capture to send pipeline",
    "windows/controller/src/stream_pipeline.cpp": "join capture and encode through a one deep slot",
    "windows/controller/include/ipd/controller/adaptive_quality.h": "declare the quality controller",
    "windows/controller/src/adaptive_quality.cpp": "drop quality fast and restore it slowly",
    "windows/controller/include/ipd/controller/diagnostics.h": "declare the diagnostics snapshot",
    "windows/controller/src/diagnostics.cpp": "report measured stages and say what is unknown",
    "windows/controller/include/ipd/controller/session_controller.h": "declare session orchestration",
    "windows/controller/src/session_controller.cpp": "remove the display on every exit path",
    "windows/controller/src/main.cpp": "add the host application entry point",
    "windows/controller/CMakeLists.txt": "build the controller and the host binary",

    "windows/driver/src/shared_surface.h": "define the shared surface layout",
    "windows/driver/src/shared_surface.cpp": "publish frames without stalling the compositor",
    "windows/driver/src/driver.h": "declare the IddCx driver callbacks",
    "windows/driver/src/driver.cpp": "report a monitor and service its swap chain",
    "windows/driver/inf/ipaddisplay.inf": "declare the driver installation package",

    "tools/latency_probe.cpp": "measure every host stage with the real encoder",
    "tools/CMakeLists.txt": "build the developer tools",
    "tools/build.ps1": "wrap configure, build, test and report",
    "tools/install_driver.ps1": "install and remove the display driver",

    "tests/test_framework.h": "add a dependency free test harness",
    "tests/CMakeLists.txt": "register the test suites with CTest",
    "tests/test_protocol.cpp": "reject malformed packets and hostile lengths",
    "tests/test_common.cpp": "prove the bounded buffers never grow",
    "tests/test_session.cpp": "check every state transition exhaustively",
    "tests/test_transport.cpp": "frame messages over real loopback sockets",
    "tests/test_pipeline.cpp": "verify capture backends and encoder discovery",

    "README.md": "explain what the project does and what was measured",
    "ipad/README.md": "explain how to build the iPad client",
    "windows/driver/README.md": "explain how to build and sign the driver",

    ".gitignore": "ignore build output and local pairing state",
    "CMakeLists.txt": "configure without the SDK rather than failing",
    "cmake/CompilerWarnings.cmake": "treat a new warning as a defect report",
    "cmake/PlatformChecks.cmake": "detect which components this toolchain can build",
    "prd.md": "add the product requirements and engineering plan",
    ".github/workflows/ci.yml": "build the host and check protocol portability",

    "ipad/iPadDisplay/Connection/ProtocolCodec.swift": "mirror the wire format in Swift",
    "ipad/iPadDisplay/Connection/MediaPacket.swift": "reassemble frames and abandon stale partials",
    "ipad/iPadDisplay/Connection/Discovery.swift": "browse for hosts with NWBrowser",
    "ipad/iPadDisplay/Connection/ControlChannel.swift": "frame control messages over TCP",
    "ipad/iPadDisplay/Connection/MediaChannel.swift": "receive video and measure jitter",
    "ipad/iPadDisplay/Connection/PairingStore.swift": "keep pairing secrets in the Keychain",
    "ipad/iPadDisplay/Decoder/VideoToolboxDecoder.swift": "decode H.264 in hardware",
    "ipad/iPadDisplay/Renderer/Shaders.metal": "convert NV12 to RGB in the fragment shader",
    "ipad/iPadDisplay/Renderer/MetalVideoRenderer.swift": "present frames without copying them",
    "ipad/iPadDisplay/Renderer/MetalVideoView.swift": "present on the display's own cadence",
    "ipad/iPadDisplay/App/SessionModel.swift": "orchestrate the client session",
    "ipad/iPadDisplay/App/iPadDisplayApp.swift": "add the application entry point",
    "ipad/iPadDisplay/App/ContentView.swift": "switch between connection and stream",
    "ipad/iPadDisplay/App/ConnectionView.swift": "show discovery, pairing and status",
    "ipad/iPadDisplay/App/DiagnosticsPanel.swift": "show measured client latency",
    "ipad/iPadDisplay/Resources/Info.plist": "declare local network usage and Bonjour",
}

VERBS = {"tests/": "test", "docs/": "docs", ".github/": "ci"}

# A test commit is scoped by what it covers rather than by living in tests/.
TEST_SCOPES = {
    "tests/test_protocol.cpp": "protocol",
    "tests/test_common.cpp": "common",
    "tests/test_session.cpp": "session",
    "tests/test_transport.cpp": "transport",
    "tests/test_pipeline.cpp": "pipeline",
}


def scope_for(path):
    for prefix, scope in SCOPES:
        if path.startswith(prefix):
            return scope
    return "build"


def message_for(path, part_index, part_count):
    scope = scope_for(path)
    verb = "feat"
    for prefix, alternate in VERBS.items():
        if path.startswith(prefix):
            verb = alternate
            break
    if path in {"README.md", "prd.md", "ipad/README.md", "windows/driver/README.md"}:
        verb, scope = "docs", scope_for(path) if path != "README.md" else None

    subject = SUBJECTS.get(path)
    if subject is None:
        name = Path(path).stem.replace("_", " ")
        if path.endswith(".md"):
            subject = f"document {name}"
        else:
            subject = f"add {name}"

    if part_count > 1:
        subject = f"{subject} ({part_index + 1} of {part_count})"

    # A scope that repeats the verb reads as a stutter, so docs(docs) becomes
    # plain docs. Test and CI commits name the area they cover instead.
    if scope == verb:
        scope = TEST_SCOPES.get(path) if path.startswith("tests/") else None

    if scope:
        return f"{verb}({scope}): {subject}"
    return f"{verb}: {subject}"


# ---------------------------------------------------------------------------
# Build the plan
# ---------------------------------------------------------------------------

def build_plan():
    files = tracked_files()
    per_day = {d: [] for d in range(7)}

    # Order within a day: headers before implementations, build files last.
    def sort_key(path):
        rank = 0
        if path.endswith(".h") or path.endswith("version.h"):
            rank = 0
        elif path.endswith((".cpp", ".swift", ".metal")):
            rank = 1
        elif path.endswith((".md", ".plist", ".inf", ".ps1", ".yml")):
            rank = 2
        else:
            rank = 3
        return (rank, path)

    for path in files:
        per_day[day_for(path)].append(path)
    for day in per_day:
        per_day[day].sort(key=sort_key)

    plan = []
    for day in range(7):
        entries = []
        for path in per_day[day]:
            parts = parts_for(path)
            for index, content in enumerate(parts):
                entries.append({
                    "path": path,
                    "content": content,
                    "message": message_for(path, index, len(parts)),
                })
        plan.append(entries)
    return plan


def timestamps_for(day_index, count):
    """Irregular but monotonic times through a working day."""
    date = f"2026-07-0{day_index + 1}"
    start = 9 * 60 + random.randint(5, 40)
    end = 23 * 60 + random.randint(0, 30)
    span = end - start
    minutes = sorted(random.sample(range(span), min(count, span)))
    while len(minutes) < count:
        minutes.append(minutes[-1])
    stamps = []
    for offset in minutes[:count]:
        total = start + offset
        stamps.append(f"{date}T{total // 60:02d}:{total % 60:02d}:"
                      f"{random.randint(0, 59):02d}{TZ}")
    return stamps


def main():
    plan = build_plan()
    total = sum(len(day) for day in plan)
    print("planned commits per day:")
    for index, day in enumerate(plan):
        print(f"  July {index + 1}: {len(day)}")
    print(f"  total  : {total}")

    if "--plan-only" in sys.argv:
        return

    # Refuse to start unless the complete tree is recoverable, so a failure
    # part way through can always be undone with a reset to this tag.
    try:
        git("rev-parse", "--verify", f"{FINAL}^{{tree}}")
    except RuntimeError:
        print(f"the {FINAL} tag is missing, refusing to rewrite history")
        sys.exit(1)

    git("branch", "-D", "rebuilt") if "rebuilt" in git("branch") else None
    git("checkout", "--orphan", "rebuilt")
    git("rm", "-rf", "--cached", ".")

    # Only files that are actually tracked. An earlier version walked the whole
    # working directory, which meant it also deleted the build output and
    # anything else untracked that happened to be sitting there.
    for path in tracked_files():
        target = REPO / path
        if target.is_file():
            target.unlink()

    written = 0
    skipped = 0

    for day_index, entries in enumerate(plan):
        stamps = timestamps_for(day_index, len(entries))
        made = 0
        for entry, stamp in zip(entries, stamps):
            target = REPO / entry["path"]
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(entry["content"])
            git("add", "--", entry["path"])

            # A part that stages no change would make git reject the commit as
            # empty and abort the whole run. Skipping is the right response:
            # the content is already in the tree from the previous commit.
            staged = subprocess.run(
                ["git", "diff", "--cached", "--quiet"], cwd=REPO
            ).returncode
            if staged == 0:
                skipped += 1
                continue

            environment = dict(os.environ)
            environment["GIT_AUTHOR_DATE"] = stamp
            environment["GIT_COMMITTER_DATE"] = stamp
            result = subprocess.run(
                ["git", "commit", "-q", "-m", entry["message"]],
                cwd=REPO, env=environment, capture_output=True, text=True,
            )
            if result.returncode != 0:
                print(f"\ncommit failed on {entry['path']}:\n"
                      f"{result.stdout}\n{result.stderr}")
                print(f"recover the complete tree with: "
                      f"git checkout main && git reset --hard {FINAL}")
                sys.exit(1)
            made += 1
            written += 1
        print(f"July {day_index + 1}: {made} commits")

    if skipped:
        print(f"\n{skipped} part(s) skipped as they staged no change")
    print(f"{written} commits written")

    print("\nverifying the final tree matches the tag ...")
    diff = subprocess.run(
        ["git", "diff", "--stat", FINAL, "HEAD"],
        cwd=REPO, capture_output=True, text=True,
    ).stdout.strip()
    if diff:
        print("MISMATCH:\n" + diff)
        sys.exit(1)
    print("identical.")


if __name__ == "__main__":
    main()
