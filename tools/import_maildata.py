#!/usr/bin/env python3
"""秀丸メールの ZIP から閲覧用データを新規作成する。Linux 専用。"""
import argparse
import ctypes
import os
from pathlib import Path
import shutil
import stat
import struct
import sys
import tempfile
import unicodedata
from zipfile import ZipFile, BadZipFile, ZIP_DEFLATED, ZIP_STORED
import zlib


MAIL = {"受信", "送信済み", "未送信", "草稿", "ゴミ箱", "User"}
ASSETS = {"受信添付", "送信添付", "受信HTML", "送信HTML"}
MARKER = ".mailfiles-v1"
METADATA = {"count.bin", "list.bin", "prop.bin", "subdir.bin", "desktop.ini", "thumbs.db"}
MAX_ENTRIES = 100_000
MAX_BYTES = 16 * 1024**3
MAX_RULE_BYTES = 4 * 1024**2
MAX_TOTAL_RULE_BYTES = 16 * 1024**2
MAX_RULE_FILES = 1024


class InvalidArchive(Exception):
    pass


def checked_entries(archive):
    """全エントリーを検査。除外対象でも不正なパスや特殊ファイルは許可しない。"""
    entries = archive.infolist()
    if len(entries) > MAX_ENTRIES or sum(i.file_size for i in entries) > MAX_BYTES:
        raise InvalidArchive("上限（10万項目、展開後16 GiB）を超えています。")
    seen = set()
    nodes = {}
    for item in entries:
        if item.flag_bits & (1 | 0x20 | 0x40 | 0x2000):
            raise InvalidArchive("暗号化または未対応の形式です。")
        if item.compress_type not in (ZIP_STORED, ZIP_DEFLATED):
            raise InvalidArchive("圧縮方式が未対応です。")
        directory = item.is_dir()
        filetype = stat.S_IFMT(item.external_attr >> 16)
        if (filetype not in (0, stat.S_IFDIR if directory else stat.S_IFREG)
                or item.external_attr & 0x400  # Windows reparse point
                or (directory and item.file_size)
                or (not directory and item.external_attr & 0x10)):
            raise InvalidArchive("特殊ファイルまたは属性の矛盾があります。")

        # UTF-8 フラグのない名前は zipfile が CP437 として返すので元バイトに戻す。
        name = item.orig_filename
        if not item.flag_bits & 0x800:
            name = name.encode("cp437").decode("cp932")
        parts = tuple(name.removesuffix("/").split("/"))
        if any(part.casefold() in (MARKER, ".ggmail", ".ggmail-v2.json") for part in parts):
            raise InvalidArchive("管理領域の予約名が含まれています。")
        if (len(parts) > 64 or len(name.encode()) > 4095 or
                any(part in ("", ".", "..") or len(part.encode()) > 255 or
                    any(c in "\\:" or ord(c) < 32 or ord(c) == 127 for c in part)
                    for part in parts)):
            raise InvalidArchive("安全でないパスがあります。")
        if parts in seen:
            raise InvalidArchive("同名の項目が複数あります。")
        seen.add(parts)
        # 暗黙の親も含め、ファイルとディレクトリの衝突や表記の揺れを検査する。
        key = ()
        for index, part in enumerate(parts, 1):
            key += (unicodedata.normalize("NFC", part).casefold(),)
            node = (part, directory or index < len(parts))
            if nodes.setdefault(key, node) != node:
                raise InvalidArchive("名前またはファイル種別の衝突があります。")
        yield item, parts


def copy_data(archive, staging, with_rules=False):
    folders = set()
    accounts = set()
    mail_count = asset_count = size = skipped = 0
    rule_count = rule_bytes = empty_rules = 0
    for item, parts in checked_entries(archive):
        dirs = parts if item.is_dir() else parts[:-1]
        # 初回移行専用。アカウント直下の現行設定だけを原文のまま保持する。
        # 管理領域を作らず、設定の変換・承認・有効化はアプリ側で別途行う。
        if (with_rules and not item.is_dir() and len(parts) == 3
                and parts[0] == "MailData" and parts[1].casefold() != "remote"
                and parts[2].casefold() == "filter.txt"):
            rule_count += 1
            rule_bytes += item.file_size
            empty_rules += int(not item.file_size)
            if (rule_count > MAX_RULE_FILES or item.file_size > MAX_RULE_BYTES
                    or rule_bytes > MAX_TOTAL_RULE_BYTES):
                raise InvalidArchive("振り分け設定の上限（1,024件、各4 MiB、合計16 MiB）を超えています。")
            with archive.open(item) as source:
                # 検査モードでも最後まで読み、空ファイルも含め CRC を確認する。
                data = source.read(MAX_RULE_BYTES + 1)
                if len(data) != item.file_size or source.read(1):
                    raise InvalidArchive("振り分け設定のサイズを確認できません。")
            if staging is not None:
                parent = staging / parts[1]
                parent.mkdir(mode=0o700, exist_ok=True)
                with (parent / "filter.txt").open("xb") as target:
                    os.fchmod(target.fileno(), 0o600)
                    target.write(data)
            continue
        if (len(dirs) < 3 or dirs[0] != "MailData" or dirs[2] not in MAIL | ASSETS
                or any(d.casefold() == "remote" for d in dirs[1:])):
            skipped += int(not item.is_dir())
            continue
        is_mail = dirs[2] in MAIL
        if is_mail:
            # 一覧用の管理ファイルしかないフォルダも空のまま残す。
            folders.add(dirs[1:])
        if item.is_dir():
            continue
        base = parts[-1].casefold()
        if (is_mail and not base.endswith(".txt")) or (not is_mail and base in METADATA):
            skipped += 1
            continue

        with archive.open(item) as source:
            prefix = source.read(2)
            if is_mail and prefix != b"\x0c!":
                skipped += 1
                continue
            if staging is None:
                # 試行時にも選択ファイルの末尾まで読み、CRCを検査する。
                while source.read(1024 * 1024):
                    pass
            else:
                path = staging.joinpath(*parts[1:])
                path.parent.mkdir(parents=True, mode=0o700, exist_ok=True)
                with path.open("xb") as target:
                    os.fchmod(target.fileno(), 0o600)
                    target.write(prefix)
                    shutil.copyfileobj(source, target, 1024 * 1024)
        accounts.add(parts[1])
        mail_count += int(is_mail)
        asset_count += int(not is_mail)
        size += item.file_size

    if not folders and not asset_count:
        raise InvalidArchive("対象となるメールフォルダ・添付・HTMLがありません。")
    for folder in folders:
        accounts.add(folder[0])
        if staging is not None:
            staging.joinpath(*folder).mkdir(parents=True, mode=0o700, exist_ok=True)
    summary = (f"アカウント {len(accounts)}件、メールファイル {mail_count}件、"
               f"添付・HTML {asset_count}件、対象 {size:,}バイト、除外ファイル {skipped}件")
    if with_rules:
        summary += (f"、別集計の振り分け設定 {rule_count}件（空 {empty_rules}件、"
                    f"{rule_bytes:,}バイト、未適用）")
    return summary


def publish_new(staging, destination):
    # POSIX rename では空の既存ディレクトリを上書きするため使用しない。
    libc = ctypes.CDLL(None, use_errno=True)
    if not hasattr(libc, "renameat2"):
        raise InvalidArchive("この環境では上書き防止付きの配置ができません。")
    renameat2 = libc.renameat2
    renameat2.argtypes = (ctypes.c_int, ctypes.c_char_p, ctypes.c_int,
                          ctypes.c_char_p, ctypes.c_uint)
    renameat2.restype = ctypes.c_int
    at_fdcwd, rename_noreplace = -100, 1
    if renameat2(at_fdcwd, os.fsencode(staging), at_fdcwd,
                 os.fsencode(destination), rename_noreplace) != 0:
        code = ctypes.get_errno()
        raise OSError(code, os.strerror(code))


def run(source, destination, apply, with_rules=False):
    if source.is_symlink() or not source.is_file():
        raise InvalidArchive("入力は通常のZIPファイルを指定してください。")
    if apply:
        if os.path.lexists(destination):
            raise FileExistsError
        if not destination.parent.is_dir() or any(p.is_symlink() for p in destination.parents):
            raise InvalidArchive("出力先の親には既存の実ディレクトリを指定してください。")
    staging = None
    try:
        with ZipFile(source) as archive:
            if apply:
                staging = Path(tempfile.mkdtemp(prefix=".maildata-", dir=destination.parent))
            result = copy_data(archive, staging, with_rules)
        if apply:
            with (staging / MARKER).open("xb") as marker:
                os.fchmod(marker.fileno(), 0o600)
                marker.write(b"mailfiles-v1\n")
            # 上位ディレクトリの既定 ACL に影響されないよう確認してから公開。
            for directory, _, _ in os.walk(staging):
                os.chmod(directory, 0o700)
            publish_new(staging, destination)
            staging = None
        return result
    finally:
        if staging is not None:
            shutil.rmtree(staging)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("zip", type=Path, help="MailData.zip")
    parser.add_argument("--dest", type=Path, default=Path.home() / "MailData",
                        help="新規作成するディレクトリ（既定は ~/MailData）")
    parser.add_argument("--apply", action="store_true", help="実際に複製する。既定は検査のみ")
    parser.add_argument("--with-rules", action="store_true",
                        help="初回の複製時に各アカウントの filter.txt も含める。設定は自動適用しない")
    args = parser.parse_args()
    old_mask = os.umask(0o077)
    try:
        result = run(args.zip.expanduser(), args.dest.expanduser(), args.apply, args.with_rules)
    except FileExistsError:
        print("中止：出力先が既に存在します。上書きしません。", file=sys.stderr)
        return 1
    except InvalidArchive as exc:
        print(f"中止：{exc}", file=sys.stderr)
        return 1
    except (OSError, BadZipFile, ValueError, RuntimeError, EOFError, struct.error, zlib.error):
        print("中止：ZIPの形式・文字コード・破損、空き容量、権限を確認してください。", file=sys.stderr)
        return 1
    finally:
        os.umask(old_mask)
    print(("複製完了：" if args.apply else "検査のみ（書き込みなし）：") + result)
    return 0


if __name__ == "__main__":
    sys.exit(main())
