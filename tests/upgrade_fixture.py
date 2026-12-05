"""Build a synthetic prior user profile with the published 0.6.14 skin format.

The installed old and new clients independently load the fixture through their normal
settings, skin-library, personal dictionary and clipboard-history code paths.
"""
import hashlib
import json
from pathlib import Path
import re
import sqlite3
import sys
import zipfile


def snake(key):
    return re.sub(r"[A-Z]", lambda match: "_" + match[0].lower(), key)


def resolved(manifest, digest):
    values = {"schema_version": 1, "id": manifest["id"], "hash": digest}
    for key in ("baseSkin", "assetScale", "fontFamily", "pressOffsetDp"):
        values[snake(key)] = manifest[key]
    for mode in ("light", "dark"):
        theme = manifest["themes"][mode]
        for key, color in sorted(theme["colors"].items()):
            values[f"{mode}_{snake(key)}"] = color
        for index, color in enumerate(theme["glow"]):
            values[f"{mode}_glow_{index}"] = color
        for name, image in sorted(theme["images"].items()):
            role = snake(name)
            values[f"{mode}_image_{role}"] = image["file"]
            values[f"{mode}_scale_{role}"] = image["scale"]
            values[f"{mode}_insets_{role}"] = ",".join(map(str, image["insets"]))
    return "".join(f"{key}={value}\n" for key, value in values.items()).encode()


def create(profile, installed, checksums):
    # Old Inno registration can already have created an empty application directory.
    profile.mkdir(exist_ok=True, parents=True)
    for managed in ["settings.ini", "clipboard.json", "skins", "user.db"]:
        if (profile / managed).exists():
            raise RuntimeError("Upgrade fixture requires a fresh CI user profile")
    registry = {"version": 1, "importEnabled": True, "hiddenBuiltins": [], "packs": []}
    for pack in json.loads(checksums.read_text(encoding="utf-8")):
        source = installed / "Skins" / pack["file"]
        digest = hashlib.sha256(source.read_bytes()).hexdigest()
        assert digest == pack["sha256"], pack["file"]
        directory = profile / "skins" / digest
        with zipfile.ZipFile(source) as archive:
            manifest = json.loads(archive.read("manifest.json"))
            assert manifest["id"] == pack["id"]
            archive.extractall(directory)
        (directory / "resolved.ini").write_bytes(resolved(manifest, digest))
        registry["packs"].append({"id": pack["id"], "hash": digest})
    selected = next(pack for pack in registry["packs"] if pack["id"] == "fangcun.geek-mechanical")
    config = {"scheme": "pinyin", "theme_mode": "dark", "page_size": 8,
              "candidate_layout": "single", "typing_glow": 0, "clipboard_enabled": 0,
              "skin": "brutal", "custom_skin_id": selected["id"], "custom_skin_hash": selected["hash"],
              "skin_library_v1": json.dumps(registry, separators=(",", ":"))}
    (profile / "settings.ini").write_bytes("".join(f"{key}={val}\n" for key, val in config.items()).encode())
    history = [{"id": f"cb-upgrade-{i}", "text": f"测试剪贴板 {i}", "pinned": i == 1,
                "createdAtMs": 1700000000000 + i, "source": "windows"} for i in range(2)]
    (profile / "clipboard.json").write_bytes(json.dumps(history, ensure_ascii=False).encode())
    with sqlite3.connect(profile / "user.db") as database:
        database.executescript("""
            CREATE TABLE personal_words (id INTEGER PRIMARY KEY AUTOINCREMENT, text TEXT NOT NULL,
                spelling TEXT NOT NULL, UNIQUE(text, spelling));
            CREATE TABLE user_freq (text TEXT PRIMARY KEY, count INTEGER NOT NULL, updatedAt INTEGER NOT NULL);
            INSERT INTO personal_words(text, spelling) VALUES ('银雾', 'yin wu');
            INSERT INTO user_freq VALUES ('银雾', 9, 1700000000000);
        """)


def user_dictionary_digest(path):
    # Use SQLite's read-only snapshot: a live TSF host can hold the DB or its WAL.
    with sqlite3.connect(path.resolve().as_uri() + "?mode=ro", uri=True, timeout=15) as db:
        db.execute("BEGIN")
        words = db.execute("SELECT id,text,spelling FROM personal_words ORDER BY id").fetchall()
        frequencies = db.execute("SELECT text,count,updatedAt FROM user_freq ORDER BY text").fetchall()
    assert any(row[1:] == ("银雾", "yin wu") for row in words)
    assert ("银雾", 9, 1700000000000) in frequencies
    return hashlib.sha256(json.dumps([words, frequencies], ensure_ascii=False).encode()).hexdigest()


if __name__ == "__main__":
    if sys.argv[1] == "--user-dictionary-digest":
        print(user_dictionary_digest(Path(sys.argv[2])))
    else:
        create(*map(Path, sys.argv[1:]))
