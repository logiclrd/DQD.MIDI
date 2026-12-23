"""Select a package identity from an exact PR/dispatch source or release tag."""
import os
import re
import subprocess

RELEASE_REPO = "logiclrd/DQD.MIDI"
OWNER = "logiclrd"
STABLE_VERSION_PATTERN = r"(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)\.(?:0|[1-9][0-9]*)"


def is_stable_version(version):
    return re.fullmatch(STABLE_VERSION_PATTERN, version) is not None


def version_from_tag(tag):
    version = tag.removeprefix("release-")
    if not tag.startswith("release-") or not is_stable_version(version):
        raise ValueError("Expected a release tag of the form release-MAJOR.MINOR.PATCH")
    return version


def requested_tag(event, ref, release_tag):
    if event == "pull_request":
        if release_tag:
            raise ValueError("PR qualification cannot select a release tag")
        return ""
    if event != "workflow_dispatch":
        raise ValueError("Unexpected qualification event")
    if ref.startswith("refs/tags/"):
        dispatch_tag = ref.removeprefix("refs/tags/")
        if release_tag and release_tag != dispatch_tag:
            raise ValueError("Release tag input does not match the dispatched tag")
        release_tag = dispatch_tag
    if release_tag:
        version_from_tag(release_tag)
    return release_tag


def resolve_git_tag(tag):
    # Resolve exactly a tag (not a branch or arbitrary SHA), peeling annotated
    # tags to their commit. The checkout has fetched tags from the repository.
    version_from_tag(tag)
    result = subprocess.run(
        ["git", "rev-parse", "--verify", f"refs/tags/{tag}^{{commit}}"],
        text=True, capture_output=True, check=False
    )
    if result.returncode:
        raise ValueError(f"Release tag {tag} does not resolve to a commit")
    return result.stdout.strip()


def select(event, repository, ref, actor, triggering_actor, sha, run_id, attempt,
           release_tag="", resolve_tag=resolve_git_tag):
    if not re.fullmatch(r"[0-9a-f]{40}", sha):
        raise ValueError("Expected an exact git checkout SHA")
    if not all(re.fullmatch(r"[1-9][0-9]*", v) for v in (run_id, attempt)):
        raise ValueError("Invalid workflow run or attempt")
    build = f"{run_id}.{attempt}"
    tag = requested_tag(event, ref, release_tag)
    if tag:
        if (repository, actor, triggering_actor) != (RELEASE_REPO, OWNER, OWNER):
            raise ValueError("Stable candidate requires explicit owner dispatch in the release repository")
        source = resolve_tag(tag)
        if not re.fullmatch(r"[0-9a-f]{40}", source):
            raise ValueError("Expected an exact release tag commit SHA")
        # A dispatch directly on a tag already has an immutable event commit.
        # Refuse it if the currently fetched tag no longer points there.
        if ref.startswith("refs/tags/") and source != sha:
            raise ValueError("Release tag no longer points to the dispatched commit")
        return version_from_tag(tag), source, build, tag, tag
    return f"0.0.0-q1.{build}.g{sha[:12]}", sha, build, "q1", ""


def main():
    sha = subprocess.check_output(["git", "rev-parse", "HEAD"], text=True).strip()
    env = os.environ
    result = select(env["GITHUB_EVENT_NAME"], env["GITHUB_REPOSITORY"], env["GITHUB_REF"],
                    env["GITHUB_ACTOR"], env["GITHUB_TRIGGERING_ACTOR"], sha,
                    env["GITHUB_RUN_ID"], env["GITHUB_RUN_ATTEMPT"],
                    env.get("RELEASE_TAG", ""))
    # The output fields have been validated or constructed from validated inputs.
    with open(env["GITHUB_OUTPUT"], "a", encoding="utf-8") as output:
        for key, value in zip(("version", "source", "build", "prefix", "tag"), result):
            print(f"{key}={value}", file=output)
            print(f"{key}={value}")


if __name__ == "__main__":
    main()
