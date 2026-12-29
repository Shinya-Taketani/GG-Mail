"""合成した ZIP だけで複製・除外・公開時の競合を確認する。"""
import os
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import unittest
import warnings
from zipfile import ZipFile, ZipInfo

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
import import_maildata as importer  # noqa: E402

ACCOUNT = "private-account"
INBOX = f"MailData/{ACCOUNT}/受信/"
MESSAGE = INBOX + "受信202604.txt"
CONTENTS = b"\x0c! test\r\nSubject: private-subject\r\n\r\nbody\r\n"


class ImportTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.home = Path(temporary.name)
        self.zip = self.home / "example.zip"
        self.dest = self.home / "MailData"

    def archive(self, *items):
        with ZipFile(self.zip, "w") as archive:
            with warnings.catch_warnings():
                warnings.simplefilter("ignore", UserWarning)
                for name, data in items:
                    archive.writestr(name, data)

    def invoke(self, *args, ok=True):
        proc = subprocess.run(
            [sys.executable, "-B", str(ROOT / "tools/import_maildata.py"), str(self.zip), *args],
            cwd=self.home, env={**os.environ, "HOME": str(self.home)},
            capture_output=True, text=True, timeout=20,
        )
        output = proc.stdout + proc.stderr
        self.assertEqual(proc.returncode, 0 if ok else 1, output)
        self.assertNotIn(ACCOUNT, output)
        self.assertNotIn("private-subject", output)
        self.assertNotIn("Traceback", output)
        self.assertEqual(list(self.home.glob(".maildata-*")), [])
        return output

    def test_preview_and_apply(self):
        prefix = f"MailData/{ACCOUNT}/"
        content = {
            MESSAGE: CONTENTS,
            INBOX + "案件/案件01.txt": CONTENTS,
            prefix + "User/ユーザー.txt": CONTENTS,
            prefix + "送信済み/送信済み.txt": CONTENTS,
            prefix + "受信添付/260410_01/資料.pdf": b"\x00\xff",
            prefix + "送信添付/260410_02/添付.txt": b"text",
            prefix + "受信HTML/260410_03/本文.htm": b"<html>",
            prefix + "送信HTML/260410_03/画像.jpg": b"image",
        }
        self.archive(*content.items(), (prefix + "草稿/", b""), (prefix + "未送信/list.bin", b""),
                     (prefix + "ゴミ箱/", b""), (prefix + "受信ログ/log.txt", CONTENTS),
                     (prefix + "送信ログ/log.txt", CONTENTS), (prefix + "account.bin", b"secret"),
                     (prefix + "Remote/mail.txt", CONTENTS), (prefix + "受信HTML/count.bin", b"1"),
                     (INBOX + "管理メモ.txt", b"not mail"), (INBOX + "prop.bin", b"1"),
                     ("MailData/AdrBook.txt", b"secret"), ("other/受信/file.txt", CONTENTS))
        self.assertIn("検査のみ", self.invoke())
        self.assertEqual(list(self.home.iterdir()), [self.zip])
        result = self.invoke("--apply")
        self.assertIn("メールファイル 4件", result)
        self.assertIn("添付・HTML 4件", result)
        content["MailData/.mailfiles-v1"] = b"mailfiles-v1\n"
        present = {}
        for path in [self.dest, *self.dest.rglob("*")]:
            self.assertFalse(path.is_symlink())
            self.assertEqual(stat.S_IMODE(path.stat().st_mode), 0o700 if path.is_dir() else 0o600)
            if path.is_file():
                present[path.relative_to(self.home).as_posix()] = path.read_bytes()
        self.assertEqual(present, content)
        for name in ("草稿", "未送信", "ゴミ箱"):
            self.assertTrue((self.dest / ACCOUNT / name).is_dir())

    def test_first_time_rules_are_opt_in_and_inert(self):
        base = f"MailData/{ACCOUNT}/"
        payload = '請求書\r\n\t"Subject:" が "請求" を含む\r\n\t→ "経理"に移動する\r\n'.encode("cp932")
        self.archive((MESSAGE, CONTENTS), (base+"filter.txt", payload),
                     ("MailData/empty/FILTER.TXT", b""), (base+"filter.bk0", b"history"),
                     (base+"FilterUpdateLog.txt", b"log"), (base+"Remote/filter.txt", b"remote"),
                     (base+"nested/filter.txt", b"nested"), ("unrelated/filter.txt", b"other"))
        before = self.zip.read_bytes()
        out = self.invoke("--with-rules")
        self.assertIn("振り分け設定 2件（空 1件", out)
        self.assertFalse(self.dest.exists())
        without = self.home / "plain"
        self.invoke("--apply", "--dest", str(without))
        self.assertFalse(list(without.rglob("filter.txt")))
        self.invoke("--with-rules", "--apply")
        self.assertEqual(self.zip.read_bytes(), before)
        paths = {p.relative_to(self.dest).as_posix(): p.read_bytes()
                 for p in self.dest.rglob("*") if p.is_file()}
        self.assertEqual(paths, {f"{ACCOUNT}/filter.txt": payload, "empty/filter.txt": b"",
                                 MESSAGE.removeprefix("MailData/"): CONTENTS,
                                 ".mailfiles-v1": b"mailfiles-v1\n"})
        self.assertFalse((self.dest / ".ggmail").exists())
        self.assertEqual(stat.S_IMODE((self.dest / ACCOUNT / "filter.txt").stat().st_mode), 0o600)
        self.invoke("--with-rules", "--apply", ok=False)
        self.assertEqual((self.dest / ACCOUNT / "filter.txt").read_bytes(), payload)

    def test_rule_input_limits_and_corruption(self):
        key = f"MailData/{ACCOUNT}/filter.txt"
        for entries in [[(key, b"x" * (importer.MAX_RULE_BYTES+1))],
                        [(key, b"x"), (key.upper(), b"y")],
                        [("MailData/.ggmail/filter.txt", b"reserved")],
                        [("MailData/.GGMAIL-V2.JSON", b"reserved")],
                        [(INBOX+".GGMAIL/config", b"reserved")]]:
            self.archive((MESSAGE, CONTENTS), *entries)
            self.invoke("--with-rules", "--apply", ok=False)
            self.assertFalse(self.dest.exists())
        self.archive((MESSAGE, CONTENTS), (key, b"current-rule"))
        self.zip.write_bytes(self.zip.read_bytes().replace(b"current-rule", b"corrupt-rule"))
        self.invoke("--with-rules", ok=False)
        self.invoke("--with-rules", "--apply", ok=False)
        self.assertFalse(self.dest.exists())

    def test_cp932_and_custom_destination(self):
        # 非 UTF-8 フラグの同じバイト長の ZIP を合成。表の第2バイトは 0x5c。
        name = INBOX + "表.txt"
        encoded = name.encode("cp932")
        dummy = "z" * len(encoded)
        self.archive((dummy, CONTENTS))
        self.zip.write_bytes(self.zip.read_bytes().replace(dummy.encode(), encoded))
        out = self.home / "custom"
        self.invoke("--apply", "--dest", str(out))
        self.assertEqual((out / ACCOUNT / "受信" / "表.txt").read_bytes(), CONTENTS)
        self.assertFalse(self.dest.exists())

    def test_existing_or_broken_link(self):
        self.archive((MESSAGE, CONTENTS))
        self.dest.mkdir()
        self.invoke("--apply", ok=False)
        self.assertFalse(list(self.dest.iterdir()))
        self.dest.rmdir()
        self.dest.symlink_to(self.home / "missing")
        self.invoke("--apply", ok=False)
        self.assertTrue(self.dest.is_symlink())

    def test_publish_race_does_not_replace_empty_destination(self):
        stage = self.home / "stage"
        stage.mkdir()
        self.dest.mkdir()
        original = self.dest.stat().st_ino
        with self.assertRaises(FileExistsError):
            importer.publish_new(stage, self.dest)
        self.assertEqual(self.dest.stat().st_ino, original)
        self.assertTrue(stage.is_dir())

    def test_invalid_names_and_collision(self):
        for other in ("../bad", INBOX + "../bad", "/absolute", "C:/bad", "a\\b", "a//b",
                      "./bad", MESSAGE, MESSAGE.upper(), MESSAGE + "/nested", INBOX[:-1],
                      "MailData/.mailfiles-v1", "MailData/.mailfiles-v1/sub/file"):
            with self.subTest(other=other):
                self.archive((MESSAGE, CONTENTS), (other, b"private-subject"))
                self.invoke("--apply", ok=False)
                self.assertFalse(self.dest.exists())

    def test_link_and_special_files_rejected_even_in_excluded_directory(self):
        for kind in (stat.S_IFLNK, stat.S_IFIFO, stat.S_IFCHR):
            info = ZipInfo("MailData/unused")
            info.create_system = 3
            info.external_attr = (kind | 0o777) << 16
            self.archive((MESSAGE, CONTENTS), (info, b"target"))
            self.invoke("--apply", ok=False)
            self.assertFalse(self.dest.exists())

    def test_encrypted_and_corrupt_zip(self):
        self.archive((MESSAGE, CONTENTS))
        data = bytearray(self.zip.read_bytes())
        data[6] |= 1
        data[data.index(b"PK\x01\x02") + 8] |= 1
        self.zip.write_bytes(data)
        self.invoke("--apply", ok=False)
        self.archive((MESSAGE, CONTENTS))
        self.zip.write_bytes(self.zip.read_bytes().replace(b"private-subject", b"private-xxxxxxx"))
        self.invoke(ok=False)
        self.invoke("--apply", ok=False)
        self.assertFalse(self.dest.exists())


if __name__ == "__main__":
    unittest.main()
