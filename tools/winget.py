#!/usr/bin/env python3
"""Writes the files that offer a release to the Windows Package Manager (winget): `winget install seohoik.Meok`, `winget upgrade`.

    python3 tools/winget.py --dist FOLDER --out FOLDER        (the FOLDER of --dist holds Meok-Setup-<ver>.exe; default: dist/ and build/winget)

Meok itself stays offline: it does not look for updates. winget does, for every program that it knows, when the user asks it to. The files go to github.com/microsoft/winget-pkgs as one pull request
for each version, under the path that this script gives them, AFTER the release is published: Microsoft downloads the installer from its address and compares its SHA-256. Check them first on
Windows: `winget validate --manifest <folder>`. Nothing is sent from here. Standard library only."""
import argparse
import hashlib
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
OWNER, NAME = "seohoik", "Meok"
ID = OWNER + "." + NAME
REPO = "https://github.com/%s/%s" % (OWNER, NAME)
SCHEMA = "1.10.0"
IN_USE = 3                                                                                  # EXIT_IN_USE of installer/meok.nsi

TEXTS = {
    "en-US": {
        "short": "PDF editor that works offline and finds and redacts personal data",
        "long": "Meok edits the text of a page, annotates, organises pages, stamps, and finds and redacts personal data such as names, Korean resident registration numbers and phone "
                "numbers. It works offline: it has no telemetry and no update check. The interface is in Korean or English.",
        "tags": ["pdf", "pdf-editor", "redaction", "annotation", "korean", "offline", "mupdf"]},
    "ko-KR": {
        "short": "개인정보를 찾아 지우는 오프라인 PDF 편집기",
        "long": "Meok(먹)은 PDF의 글자를 고치고, 주석을 달고, 개인정보(이름, 주민등록번호, 전화번호)를 찾아 지우고, 쪽을 정리하고, 워터마크를 넣는 프로그램입니다. 인터넷을 쓰지 않습니다.",
        "tags": ["pdf", "pdf편집", "개인정보", "가리기", "주석"]},
}


def text(kind, pairs):
    """YAML with every text in double quotes (a JSON text is also a YAML text); a value that is no str is written as it is."""
    out = ["# Written by tools/winget.py of %s" % REPO, "# yaml-language-server: $schema=https://aka.ms/winget-manifest.%s.%s.schema.json" % (kind, SCHEMA), ""]
    for k, v in pairs + [("ManifestType", kind), ("ManifestVersion", SCHEMA)]:
        if isinstance(v, list):
            out.append(k + ":")
            for item in v:
                if isinstance(item, dict):
                    for n, (ik, iv) in enumerate(item.items()):
                        out.append("%s%s: %s" % ("  " if n else "- ", ik, json.dumps(iv, ensure_ascii=False)))
                else:
                    out.append("- " + json.dumps(item, ensure_ascii=False))
        else:
            out.append("%s: %s" % (k, json.dumps(v, ensure_ascii=False)))
    return "\n".join(out) + "\n"


def manifests(version, date, sha):
    head = [("PackageIdentifier", ID), ("PackageVersion", version)]
    files = {ID + ".yaml": text("version", head + [("DefaultLocale", "en-US")])}
    files[ID + ".installer.yaml"] = text("installer", head + [
        ("InstallerType", "nullsoft"), ("Scope", "user"), ("InstallModes", ["interactive", "silent", "silentWithProgress"]), ("UpgradeBehavior", "install"),
        ("ExpectedReturnCodes", [{"InstallerReturnCode": IN_USE, "ReturnResponse": "packageInUseByApplication"}]),
        ("FileExtensions", ["pdf"]), ("ProductCode", NAME), ("ReleaseDate", date), ("MinimumOSVersion", "10.0.0.0"),
        ("Installers", [{"Architecture": "x64", "InstallerUrl": "%s/releases/download/v%s/Meok-Setup-%s.exe" % (REPO, version, version), "InstallerSha256": sha.upper()}])])
    for lang, t in TEXTS.items():
        kind = "defaultLocale" if lang == "en-US" else "locale"
        if not (3 <= len(t["short"]) <= 256 and 3 <= len(t["long"]) <= 10000 and len(t["tags"]) <= 16 and max(map(len, t["tags"])) <= 40):
            raise SystemExit("winget: a text of %s is too long" % lang)
        files["%s.locale.%s.yaml" % (ID, lang)] = text(kind, head + [
            ("PackageLocale", lang), ("Publisher", OWNER), ("PublisherUrl", "https://github.com/" + OWNER), ("PublisherSupportUrl", REPO + "/issues"), ("PackageName", NAME), ("PackageUrl", REPO),
            ("License", "AGPL-3.0-or-later"), ("LicenseUrl", "%s/blob/v%s/LICENSE" % (REPO, version)), ("ShortDescription", t["short"]), ("Description", t["long"]), ("Tags", t["tags"]),
            ("ReleaseNotesUrl", "%s/releases/tag/v%s" % (REPO, version))])
    return files


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--dist", type=Path, default=ROOT / "dist")
    ap.add_argument("--out", type=Path, default=ROOT / "build" / "winget")
    a = ap.parse_args()
    setups = sorted(a.dist.glob("Meok-Setup-*.exe"))
    if len(setups) != 1:
        raise SystemExit("winget: one Meok-Setup-<ver>.exe is needed in %s, found %d" % (a.dist, len(setups)))
    version = re.fullmatch(r"Meok-Setup-(\d+\.\d+\.\d+)\.exe", setups[0].name).group(1)
    date = dict(line.split("=", 1) for line in (ROOT / "VERSION").read_text("utf-8").split())["date"]
    sha = hashlib.sha256(setups[0].read_bytes()).hexdigest()
    sums = a.dist / "SHA256SUMS"
    if sums.is_file() and "%s  %s\n" % (sha, setups[0].name) not in sums.read_text("utf-8"):
        raise SystemExit("winget: %s is not the file that SHA256SUMS names" % setups[0].name)
    d = a.out / "manifests" / OWNER[0].lower() / OWNER / NAME / version
    d.mkdir(parents=True, exist_ok=True)
    for name, body in manifests(version, date, sha).items():
        (d / name).write_bytes(body.encode("utf-8"))
    print(d)


if __name__ == "__main__":
    sys.exit(main())
