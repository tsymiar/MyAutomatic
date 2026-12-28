#!/usr/bin/env python3
# scripts/import_chat.py
"""把第三方导出的聊天记录转换成项目需要的格式。

输入自动识别，也可用 --format 指定：
    plain    每行「昵称: 内容」的纯文本
    wechat   微信导出 txt：时间行 + 消息行，消息可跨多行
    qq       QQ 导出 txt：时间行「时间 昵称(QQ号)」+ 消息行
    csv      CSV/TSV：时间/发送者/内容三列，列名自动匹配
    json     JSON 数组或 JSONL：时间/发送者/内容字段，或 role/content 结构

输出 corpus/raw/chat.txt（每行「我: …」或「对方: …」），
加 --sharegpt 时另生成 ShareGPT JSONL 训练集/验证集。
用 --me 指定自己，其余发言者归为「对方」。

示例：
    python scripts/import_chat.py --input ~/Downloads/xjy --output corpus/raw/chat.txt \\
        --me 我的昵称,我的备注 --sharegpt

"""
import argparse
import csv
import fnmatch
import importlib.util
import io
import json
import re
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Dict, Iterable, List, Optional, Tuple


def _load_data_utils():
    """按文件加载 data_utils，绕过 utils/__init__.py，避免仅为转换而依赖 torch"""
    path = Path(__file__).resolve().parent / "utils" / "data_utils.py"
    spec = importlib.util.spec_from_file_location("cyber_data_utils", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


_data_utils = _load_data_utils()
clean_text = _data_utils.clean_text
convert_raw_to_sharegpt = _data_utils.convert_raw_to_sharegpt

SUPPORTED_SUFFIXES = {".txt", ".log", ".md", ".csv", ".tsv", ".json", ".jsonl", ".ndjson"}
IMAGE_SUFFIXES = {".png", ".jpg", ".jpeg", ".bmp", ".webp", ".tif", ".tiff"}
PDF_SUFFIXES = {".pdf"}


def _load_ocr_utils():
    """按需加载 OCR 模块，没装 PIL / tesseract 时不影响纯文本导入"""
    path = Path(__file__).resolve().parent / "utils" / "ocr_utils.py"
    spec = importlib.util.spec_from_file_location("cyber_ocr_utils", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module

TS_RE = re.compile(r"^\s*(\d{4}[-/]\d{1,2}[-/]\d{1,2})[ T](\d{1,2}:\d{2}(?::\d{2})?)\s*(.*)$")
TS_FIRST_RE = re.compile(r"^\s*(\d{4}[-/]\d{1,2}[-/]\d{1,2})[ T](\d{1,2}:\d{2}(?::\d{2})?)")
SENDER_FIRST_RE = re.compile(r"^\s*(\S{1,32})\s+(\d{4}[-/]\d{1,2}[-/]\d{1,2})[ T]\d{1,2}:\d{2}")
PLAIN_RE = re.compile(r"^\s*([^:：]{1,32})[:：]\s*(.*)$")
QQ_SENDER_RE = re.compile(r"^(.*?)\s*[（(]\d+[)）]\s*$")

NOISE_PATTERNS = [
    r"撤回了一条消息", r"^[\[【][^\]】]{1,8}[\]】]$", r"^你已添加了", r"以上是打招呼的内容",
    r"^系统消息", r"^-\s*$", r"^—+$", r"^=+$",
    r"通过了你的朋友验证请求", r"现在可以开始聊天了", r"领取了.*红包", r"拍了拍",
    r"加入了群聊", r"邀请.*加入了群聊", r"修改群名为", r"开启了朋友验证",
    r"正在输入", r"以下为新消息", r"查看更多消息", r"长按识别",
    r"当前版本不支持该消息类型", r"当前版本不支持此类型", r"请及时更新到最新版本",
    r"来自微信收藏", r"^(微信|收藏)$",
    r"^[=~^│|═—\-]\s*(红包|图片|视频|语音|表情|位置|名片|文件)$",
    r"^[=~^│|═—\-]\s*[A-Za-z0-9 .:·]{1,8}$",
]

TIME_KEYS = ("时间", "time", "createtime", "strtime", "msgtime", "date", "发送时间", "日期")
SENDER_KEYS = ("发送者", "昵称", "nickname", "sender", "strsender", "from", "发送人", "talker", "name")
CONTENT_KEYS = ("内容", "消息", "strcontent", "content", "message", "text", "正文", "msg")
ROLE_KEYS = ("role", "isSend", "is_send", "direction", "type")
SELF_ROLE_VALUES = {"user", "human", "self", "me", "mine", "send", "out", "1", "true", "我", "自己"}
OTHER_ROLE_VALUES = {"assistant", "gpt", "bot", "other", "receive", "recv", "in", "0", "false",
                     "对方", "ta"}

SELF, OTHER = "self", "other"


@dataclass
class Msg:
    """一条消息：speaker 为导出文件里的原始称呼，role 归一化后为 self/other"""
    speaker: str
    text: str
    timestamp: str = ""
    role: str = ""

    def single_line(self) -> str:
        """raw 格式按行存储，消息内的换行折叠为空格"""
        return re.sub(r"\s+", " ", self.text).strip()


def read_text(path: Path) -> Optional[str]:
    """按 utf-8/utf-16/gb18030 依次尝试解码，失败返回 None"""
    try:
        raw = path.read_bytes()
    except OSError as e:
        print(f"⚠ 读取失败: {path} ({e})", file=sys.stderr)
        return None
    if raw[:2] in (b"\xff\xfe", b"\xfe\xff"):
        return raw.decode("utf-16", errors="replace")
    for enc in ("utf-8-sig", "utf-8", "gb18030"):
        try:
            return raw.decode(enc)
        except UnicodeDecodeError:
            continue
    return raw.decode("utf-8", errors="replace")


def detect_format(path: Path, text: str) -> str:
    """根据扩展名与首屏内容猜格式，无法识别时返回 unknown"""
    suffix = path.suffix.lower()
    if suffix in (".csv", ".tsv"):
        return "csv"
    if suffix in (".json", ".jsonl", ".ndjson"):
        return "json"
    head = [ln for ln in text.splitlines()[:200] if ln.strip()]
    if not head:
        return "unknown"
    if any(TS_RE.match(ln) or SENDER_FIRST_RE.match(ln) for ln in head):
        return "wechat"
    if any(PLAIN_RE.match(ln) for ln in head):
        return "plain"
    try:
        json.loads(text)
        return "json"
    except ValueError:
        return "unknown"


def parse_plain(text: str) -> List[Msg]:
    """纯文本「昵称: 内容」，无前缀的行并入上一条消息"""
    msgs: List[Msg] = []
    for line in text.splitlines():
        m = PLAIN_RE.match(line)
        if m and m.group(2).strip():
            msgs.append(Msg(m.group(1).strip(), m.group(2)))
        elif msgs and line.strip():
            msgs[-1].text += "\n" + line.strip()
    return msgs


def parse_timestamped(text: str) -> List[Msg]:
    """微信/QQ 导出：兼容写法：`时间  昵称` 与 `时间  昵称:`（导出工具常带尾冒号）。
    """
    msgs: List[Msg] = []
    for line in text.splitlines():
        m = TS_RE.match(line)
        if m:
            stamp = f"{m.group(1)} {m.group(2)}"
            speaker = QQ_SENDER_RE.sub(r"\1", m.group(3).strip()).strip(":： ")
            if speaker:
                msgs.append(Msg(speaker, "", stamp))
                continue
        m2 = SENDER_FIRST_RE.match(line)
        if m2:
            msgs.append(Msg(m2.group(1).strip(":： "), "", m2.group(2)))
            continue
        if msgs and line.strip():
            msgs[-1].text += ("\n" if msgs[-1].text else "") + line.strip()
    return msgs


def _pick(record: Dict, keys: Iterable[str]) -> str:
    lower = {str(k).strip().lower(): v for k, v in record.items()}
    for key in keys:
        val = lower.get(key.lower())
        if isinstance(val, (str, int, float)) and str(val).strip():
            return str(val).strip()
    return ""


def _speaker_of(record: Dict) -> str:
    speaker = _pick(record, SENDER_KEYS) or _pick(record, ROLE_KEYS)
    return speaker


def _record_to_msg(record: Dict) -> Optional[Msg]:
    if not isinstance(record, dict):
        return None
    text = _pick(record, CONTENT_KEYS)
    speaker = _speaker_of(record)
    if not text or not speaker:
        return None
    return Msg(speaker, text, _pick(record, TIME_KEYS))


def _iter_json_records(obj) -> Iterable[Dict]:
    if isinstance(obj, list):
        yield from obj
        return
    if isinstance(obj, dict):
        for key in ("messages", "data", "chat", "records", "items", "list", "conversations"):
            sub = obj.get(key)
            if isinstance(sub, list):
                yield from sub
                return
        yield obj


def parse_json(text: str) -> List[Msg]:
    """JSON 数组 / JSONL，字段名走候选表，兼容 role/content 与 ShareGPT 结构"""
    records: List[Dict] = []
    stripped = text.strip()
    try:
        records = list(_iter_json_records(json.loads(stripped)))
    except ValueError:
        for line in stripped.splitlines():
            line = line.strip()
            if not line:
                continue
            try:
                records.extend(_iter_json_records(json.loads(line)))
            except ValueError:
                continue
    msgs: List[Msg] = []
    for record in records:
        if isinstance(record, dict) and "conversations" in record:
            record = {"messages": record["conversations"]}
        msg = _record_to_msg(record) if isinstance(record, dict) and "messages" not in record else None
        if msg is not None:
            msgs.append(msg)
        elif isinstance(record, dict):
            for sub in _iter_json_records(record):
                sub_msg = _record_to_msg(sub)
                if sub_msg is not None:
                    msgs.append(sub_msg)
    return msgs


def parse_csv(text: str) -> List[Msg]:
    """CSV/TSV 导出，列名按候选表匹配，匹配失败时按「时间/发送者/内容」的位置兜底"""
    sample = text[:4096]
    try:
        dialect = csv.Sniffer().sniff(sample, delimiters=",;\t")
    except csv.Error:
        dialect = csv.excel
    reader = csv.reader(io.StringIO(text), dialect)
    rows = [row for row in reader if any(cell.strip() for cell in row)]
    if not rows:
        return []
    header = [cell.strip() for cell in rows[0]]
    lower = [cell.lower() for cell in header]
    idx = {
        "time": next((i for i, c in enumerate(lower) if c in TIME_KEYS), -1),
        "speaker": next((i for i, c in enumerate(lower) if c in SENDER_KEYS), -1),
        "text": next((i for i, c in enumerate(lower) if c in CONTENT_KEYS), -1),
    }
    if min(idx.values()) < 0:
        if len(header) < 3:
            return []
        idx = {"time": 0, "speaker": 1, "text": 2}
    body = rows[1:]
    msgs: List[Msg] = []
    for row in body:
        if len(row) <= max(idx.values()):
            continue
        speaker = row[idx["speaker"]].strip()
        content = row[idx["text"]].strip()
        if speaker and content:
            msgs.append(Msg(speaker, content, row[idx["time"]].strip()))
    return msgs


PARSERS = {
    "plain": parse_plain,
    "wechat": parse_timestamped,
    "qq": parse_timestamped,
    "csv": parse_csv,
    "json": parse_json,
}


def parse_file(path: Path, forced_format: str = "auto", sort_time: bool = True) -> List[Msg]:
    """读一个文件并解析；导出倒序时默认按时间戳升序还原对话"""
    text = read_text(path)
    if text is None or not text.strip():
        return []
    text = text.replace("\ufeff", "")  # 多段拼接的导出文件中间会残留 BOM
    fmt = detect_format(path, text) if forced_format == "auto" else forced_format
    parser = PARSERS.get(fmt)
    if parser is None:
        print(f"⚠ 跳过无法识别的文件: {path}", file=sys.stderr)
        return []
    msgs = parser(text)
    if sort_time and msgs and all(msg.timestamp for msg in msgs):
        msgs = sorted(msgs, key=lambda msg: msg.timestamp)
    return msgs


def _is_noise(text: str) -> bool:
    return any(re.search(pat, text) for pat in NOISE_PATTERNS)


def _infer_self_speaker(msgs: List[Msg], me_names: List[str]) -> Optional[str]:
    """确定哪一方算「我」：优先 --me，其次昵称含「我」，再次 role 取值，否则首个发言者"""
    if me_names:
        for msg in msgs:
            if msg.speaker in me_names:
                return msg.speaker
        return me_names[0] if msgs else None
    for msg in msgs:
        if "我" in msg.speaker:
            return msg.speaker
    for msg in msgs:
        if msg.speaker.strip().lower() in SELF_ROLE_VALUES:
            return msg.speaker
    return msgs[0].speaker if msgs else None


def _role_of(speaker: str, me_names: List[str], fallback_self: Optional[str]) -> str:
    """把说话人归一化为 self/other：先看 role 取值，再看 --me，最后回退首个发言人"""
    low = speaker.strip().lower()
    if low in SELF_ROLE_VALUES:
        return SELF
    if low in OTHER_ROLE_VALUES:
        return OTHER
    if me_names:
        return SELF if low in {name.lower() for name in me_names} else OTHER
    return SELF if speaker == fallback_self else OTHER


def normalize(msgs: List[Msg], me_names: List[str], drop_noise: bool = True) -> List[Msg]:
    """清洗、合并连续同一人的消息，并把 speaker 归一化为 self/other"""
    cleaned = []
    for msg in msgs:
        text = clean_text(msg.single_line())
        if not text or (drop_noise and _is_noise(text)):
            continue
        cleaned.append(Msg(msg.speaker, text, msg.timestamp))
    if not cleaned:
        return []
    fallback_self = _infer_self_speaker(cleaned, me_names)
    merged: List[Msg] = []
    for msg in cleaned:
        role = _role_of(msg.speaker, me_names, fallback_self)
        if merged and merged[-1].role == role:
            merged[-1].text = f"{merged[-1].text} {msg.text}"
            merged[-1].timestamp = merged[-1].timestamp or msg.timestamp
        else:
            merged.append(Msg(msg.speaker, msg.text, msg.timestamp, role))
    return merged


def sessions_to_raw_lines(sessions: List[List[Msg]], self_name: str, other_name: str) -> List[str]:
    """会话 -> raw 文本行；会话之间插入空行（转换时会被忽略）"""
    lines: List[str] = []
    for idx, session in enumerate(sessions):
        if idx:
            lines.append("")
        for msg in session:
            label = self_name if msg.role == SELF else other_name
            lines.append(f"{label}: {msg.text}")
    return lines


def write_raw(sessions: List[List[Msg]], output: Path, self_name: str, other_name: str) -> int:
    lines = sessions_to_raw_lines(sessions, self_name, other_name)
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text("\n".join(lines) + "\n", encoding="utf-8")
    return sum(1 for line in lines if line)


def write_sharegpt(sessions: List[List[Msg]], train_path: Path, val_path: Path,
                   val_ratio: float, self_name: str, other_name: str) -> int:
    """会话 -> ShareGPT JSONL；尾部按比例切出验证集"""
    convs = convert_raw_to_sharegpt(sessions_to_raw_lines(sessions, self_name, other_name),
                                    self_name, other_name)
    n_val = max(1, int(round(len(convs) * val_ratio))) if len(convs) > 1 else 0
    train, val = convs[:len(convs) - n_val], convs[len(convs) - n_val:]
    for path, data in ((train_path, train), (val_path, val)):
        path.parent.mkdir(parents=True, exist_ok=True)
        with open(path, "w", encoding="utf-8") as f:
            for conv in data:
                f.write(json.dumps(conv, ensure_ascii=False) + "\n")
    return len(convs)


def collect_files(input_path: Path, with_ocr: bool = False,
                  excludes: Optional[List[str]] = None) -> List[Path]:
    """文件直接返回；目录递归收集支持的扩展名（跳过隐藏目录与 --exclude 匹配项）"""
    suffixes = set(SUPPORTED_SUFFIXES)
    if with_ocr:
        suffixes |= IMAGE_SUFFIXES | PDF_SUFFIXES
    if input_path.is_file():
        return [input_path]
    patterns = excludes or []
    files = [
        f for f in sorted(input_path.rglob("*"))
        if f.is_file() and f.suffix.lower() in suffixes
        and not any(part.startswith(".") for part in f.relative_to(input_path).parts)
        and not any(fnmatch.fnmatch(f.name, pattern) for pattern in patterns)
    ]
    return files


def _ocr_msgs(path: Path, lang: str, engine: str) -> List[Msg]:
    """截图/PDF -> 消息：按气泡颜色/位置判定角色，逐行输出后由 normalize 合并"""
    ocr = _load_ocr_utils()
    msgs: List[Msg] = []
    pages = ocr.ocr_pages(path, lang, engine)
    image = None
    if path.suffix.lower() in IMAGE_SUFFIXES:
        from PIL import Image
        image = Image.open(path).convert("RGB")
    for lines, width in pages:
        for role, text in ocr.lines_to_turns(lines, width, image):
            if role == ocr.LABEL_ROLE:
                speaker, _, content = text.partition("：")
                msgs.append(Msg(speaker.strip(), content))
                continue
            msgs.append(Msg("我" if role == SELF else "对方", text))
    if image is not None:
        image.close()
    return msgs


def parse_any(path: Path, forced_format: str, sort_time: bool, ocr_lang: str,
              ocr_engine: str = "auto") -> List[Msg]:
    """按扩展名分派：图片/PDF 走 OCR，其余走文本解析"""
    suffix = path.suffix.lower()
    if suffix in IMAGE_SUFFIXES or suffix in PDF_SUFFIXES:
        return _ocr_msgs(path, ocr_lang, ocr_engine)
    return parse_file(path, forced_format, sort_time)


def _build_parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(
        description="把聊天记录导出转换成项目需要的 raw / ShareGPT 格式",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog="示例: python scripts/import_chat.py --input ~/Downloads/xjy --me 我的昵称 --sharegpt",
    )
    parser.add_argument("--input", required=True, help="聊天记录文件或目录")
    parser.add_argument("--output", default="corpus/raw/chat.txt", help="raw 输出路径")
    parser.add_argument("--format", default="auto",
                        choices=["auto", "plain", "wechat", "qq", "csv", "json"], help="输入格式")
    parser.add_argument("--me", default="",
                        help="自己的昵称/备注（多个用逗号分隔）；对方无需指定，未匹配的一律算对方")
    parser.add_argument("--self_name", default="我", help="raw 输出中自己的标签")
    parser.add_argument("--other_name", default="对方", help="raw 输出中对方的标签")
    parser.add_argument("--keep-noise", action="store_true", help="保留系统提示、[图片] 等噪声消息")
    parser.add_argument("--no-sort-time", dest="sort_time", action="store_false",
                        help="保持导出文件原有时序（默认按时间戳升序，修复倒序导出）")
    parser.add_argument("--sharegpt", action="store_true", help="同时生成 ShareGPT 训练/验证集")
    parser.add_argument("--train-output", default="corpus/processed/train.txt", help="训练集输出路径")
    parser.add_argument("--val-output", default="corpus/processed/check.txt", help="验证集输出路径")
    parser.add_argument("--val-ratio", type=float, default=0.1, help="验证集比例")
    parser.add_argument("--dry-run", action="store_true", help="只解析统计，不写文件")
    parser.add_argument("--ocr", action="store_true",
                        help="同时导入截图(.png/.jpg)与 PDF")
    parser.add_argument("--ocr-engine", default="auto", choices=["auto", "paddle", "vision", "tesseract"],
                        help="OCR 后端：auto（默认，优先 PaddleOCR，其次 Vision/tesseract）"
                             "/paddle/vision/tesseract")
    parser.add_argument("--ocr-lang", default="chi_sim+eng",
                        help="tesseract 语言包（默认 chi_sim+eng，PaddleOCR/Vision 下忽略）")
    parser.add_argument("--exclude", action="append", default=[], metavar="PATTERN",
                        help="跳过匹配的文件名，支持 * ? 通配，可多次指定（如 --exclude '①*'）")
    return parser


def _resolve_ocr(args) -> Tuple[str, str]:
    """按可用性回退 OCR 后端，返回实际使用的语言包与引擎"""
    ocr_lang = args.ocr_lang
    ocr_engine = args.ocr_engine
    if not args.ocr:
        return ocr_lang, ocr_engine
    helper = _load_ocr_utils()
    if ocr_engine == "paddle" and not helper.paddle_available():
        print("⚠ 未安装 PaddleOCR，回退到 auto 选择可用后端", file=sys.stderr)
        ocr_engine = "auto"
    resolved = helper.resolve_engine(ocr_engine)
    if resolved == "tesseract":
        ocr_lang, warning = helper.pick_lang(args.ocr_lang)
        if warning:
            print(f"⚠ {warning}（实际使用: {ocr_lang}）", file=sys.stderr)
    if ocr_engine != "auto" and resolved != ocr_engine:
        print(f"⚠ {ocr_engine} 不可用，实际使用 {resolved}", file=sys.stderr)
    return ocr_lang, ocr_engine


def _parse_sessions(files, args, ocr_lang: str, ocr_engine: str):
    """逐文件解析并归一化会话，同时统计说话人出现次数"""
    me_names = [name.strip() for name in args.me.replace("，", ",").split(",") if name.strip()]
    sessions: List[List[Msg]] = []
    speakers: Dict[str, int] = {}
    for index, path in enumerate(files, 1):
        print(f"[{index}/{len(files)}] 处理 {path.name}", file=sys.stderr, flush=True)
        try:
            msgs = parse_any(path, args.format, args.sort_time, ocr_lang, ocr_engine)
        except RuntimeError as e:
            print(f"⚠ {path.name}: {e}", file=sys.stderr)
            continue
        if not msgs:
            print(f"  跳过（无内容）: {path.name}")
            continue
        for msg in msgs:
            speakers[msg.speaker] = speakers.get(msg.speaker, 0) + 1
        session = normalize(msgs, me_names, drop_noise=not args.keep_noise)
        if (len(session) < 2 or len({msg.role for msg in session}) < 2) and me_names:
            # --me 未覆盖本文件说话人时，按本文件内的发言者推断身份
            session = normalize(msgs, [], drop_noise=not args.keep_noise)
        if len(session) < 2 or len({msg.role for msg in session}) < 2:
            # 合并转发截图常有多个昵称，没指定 --me 时全部归入一方会配对失败
            label_speakers = {msg.speaker for msg in msgs}
            if len(label_speakers) > 2 and not me_names:
                top = sorted(label_speakers)[:6]
                print(f"  跳过（不是对话，无法配对）: {path.name}；"
                      f"若为转发截图，请用 --me 指定自己（候选: {', '.join(top)}）")
            else:
                print(f"  跳过（不是对话，无法配对）: {path.name}")
            continue
        sessions.append(session)
        print(f"  {path.name}: {len(msgs)} -> {len(session)} 条对话有效")
    return sessions, speakers


def main() -> int:
    args = _build_parser().parse_args()

    input_path = Path(args.input).expanduser()
    if not input_path.exists():
        print(f"✗ 输入不存在: {input_path}", file=sys.stderr)
        return 1
    files = collect_files(input_path, with_ocr=args.ocr, excludes=args.exclude)
    if not files:
        print(f"✗ 未找到可解析的文件: {input_path}", file=sys.stderr)
        return 1

    ocr_lang, ocr_engine = _resolve_ocr(args)
    sessions, speakers = _parse_sessions(files, args, ocr_lang, ocr_engine)

    if not sessions:
        print("✗ 没有任何有效消息，请检查 --format / --me 是否正确", file=sys.stderr)
        return 1

    total = sum(len(session) for session in sessions)
    print(f"✓ 解析完成: {len(files)} 个文件, {len(sessions)} 个会话, {total} 条消息")
    print("  识别到的说话人: " + ", ".join(f"{k}({v})" for k, v in sorted(speakers.items(),
                                                          key=lambda kv: -kv[1])))
    if args.dry_run:
        print("  --dry-run: 未写入文件")
        return 0

    output = Path(args.output).expanduser()
    lines = write_raw(sessions, output, args.self_name, args.other_name)
    print(f"✓ raw 已写入 {output}（{lines} 行）")
    if args.sharegpt:
        convs = write_sharegpt(sessions, Path(args.train_output).expanduser(),
                               Path(args.val_output).expanduser(),
                               args.val_ratio, args.self_name, args.other_name)
        print(f"✓ ShareGPT 已写入 {args.train_output} / {args.val_output}（共 {convs} 组对话）")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        print("\n⚠ 已中断（Ctrl+C），未写入未完成的结果", file=sys.stderr)
        sys.exit(130)
