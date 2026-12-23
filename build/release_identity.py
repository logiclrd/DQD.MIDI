"""Select the package identity; stable candidates require explicit owner dispatch."""
import os
import re
import subprocess

STABLE_VERSION = "1.0.0"
RELEASE_REPO = "logiclrd/DQD.MIDI"
RELEASE_REF = "refs/heads/arc/midi-1-device-transport-release"
OWNER = "logiclrd"


def select(event, repository, ref, actor, triggering_actor, sha, run_id, attempt,
           release_version="", expected_source=""):
    if not re.fullmatch(r"[0-9a-f]{40}", sha):
        raise ValueError("Expected an exact git checkout SHA")
    if not all(re.fullmatch(r"[1-9][0-9]*", v) for v in (run_id, attempt)):
        raise ValueError("Invalid workflow run or attempt")
    build = f"{run_id}.{attempt}"
    if release_version or expected_source:
        if (event, repository, ref, actor, triggering_actor) != (
                "workflow_dispatch", RELEASE_REPO, RELEASE_REF, OWNER, OWNER):
            raise ValueError("Stable candidate requires explicit owner dispatch on the release branch")
        if release_version != STABLE_VERSION or expected_source != sha:
            raise ValueError("Specify the approved stable version and exact checked-out source SHA")
        return STABLE_VERSION, sha, build, "r1-stable"
    if event not in ("pull_request", "workflow_dispatch"):
        raise ValueError("Unexpected qualification event")
    return f"0.0.0-q1.{build}.g{sha[:12]}", sha, build, "q1"


def main():
    sha = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    env = os.environ
    result = select(env["GITHUB_EVENT_NAME"], env["GITHUB_REPOSITORY"], env["GITHUB_REF"],
                    env["GITHUB_ACTOR"], env["GITHUB_TRIGGERING_ACTOR"], sha,
                    env["GITHUB_RUN_ID"], env["GITHUB_RUN_ATTEMPT"],
                    env.get("RELEASE_VERSION", ""), env.get("EXPECTED_SOURCE", ""))
    # The output fields have been validated or constructed from validated inputs.
    with open(env["GITHUB_OUTPUT"], "a", encoding="utf-8") as output:
        for key, value in zip(("version", "source", "build", "prefix"), result):
            print(f"{key}={value}", file=output)
            print(f"{key}={value}")


if __name__ == "__main__":
    main()
