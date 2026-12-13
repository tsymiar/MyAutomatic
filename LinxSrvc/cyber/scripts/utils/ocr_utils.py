# scripts/utils/ocr_utils.py
"""截图 / PDF 文字抽取（可选）。

后端：macOS Vision（需 swiftc）优先，其余平台用 tesseract。
角色按对齐推断：靠右 = 我，靠左 = 对方；时间戳、系统提示会被过滤。
PDF 优先抽内嵌位图（跨平台），否则 pdftoppm / gs / sips 渲染。
"""
import hashlib
import json
import re
import shutil
# 仅调用 tesseract、swiftc 等本机固定工具
import subprocess  # nosec B404
import sys
import tempfile
import zlib
from pathlib import Path
from typing import List, Optional, Tuple

from PIL import Image, ImageOps, ImageStat

DEFAULT_LANG = "chi_sim+eng"
VISION_LANGS = ["zh-Hans", "en-US"]
CHUNK_HEIGHT = 4000
CHUNK_OVERLAP = 150
MIN_WIDTH = 1000
MAX_PDF_PIXELS = 400_000_000


def _run(args: List[str], **kwargs):
    """执行本机白名单工具；命令由代码拼装，不接收外部传入的原始命令。"""
    return subprocess.run(args, **kwargs)  # nosec B603


Line = Tuple[str, int, int, int, int]  # text, left, top, right, bottom
Page = Tuple[List[Line], int]          # 行列表, 图片宽度

LABEL_ROLE = "label"
LABEL_RE = re.compile(r"^([\u4e00-\u9fa5A-Za-z][\u4e00-\u9fa5A-Za-z0-9_\-]{0,7})\s*[:：]\s*(\S.*)$")
SPEAKER_ONLY_RE = re.compile(r"^([\u4e00-\u9fa5A-Za-z][\u4e00-\u9fa5A-Za-z0-9_\-]{0,7})\s*[:：]$")
LABEL_PAGE_RATIO = 0.15
URL_LABELS = {"http", "https", "www"}

META_PATTERNS = [
    re.compile(r"^\s*\d{1,2}[:：]\d{2}(\s*[AaPp][Mm])?\s*$"),
    re.compile(r"^\s*\d{4}\s*[-/.年].*\d{1,2}[:：]\d{2}.*$"),
    re.compile(r"^\s*(昨天|今天|前天|星期[一二三四五六日天]|周[一二三四五六日天]).{0,12}$"),
    re.compile(r"^[\W_]{0,3}$"),
]


# ------------------ 后端探测 ------------------
def install_hint() -> str:
    """按平台给出 OCR 依赖安装提示"""
    if sys.platform == "darwin":
        return ("macOS：xcode-select --install 用系统 Vision（推荐），"
                "或 brew install tesseract tesseract-lang；PDF 渲染另装 brew install poppler")
    if sys.platform.startswith("linux"):
        return ("Linux：sudo apt install tesseract-ocr tesseract-ocr-chi-sim poppler-utils"
                "（Arch: pacman -S tesseract tesseract-data-chi_sim poppler）")
    return ("其他平台：安装 tesseract 并配置 TESSDATA_PREFIX，"
            "PDF 渲染需 poppler（pdftoppm）或 ghostscript（gs）")


def tesseract_cmd() -> Optional[str]:
    return shutil.which("tesseract")


def _project_dir() -> Path:
    return Path(__file__).resolve().parent


def vision_source() -> Path:
    return _project_dir() / "vision_ocr.swift"


def vision_binary() -> Optional[str]:
    """编译并缓存 Swift OCR 程序；不可用时返回 None"""
    source = vision_source()
    swiftc = shutil.which("swiftc")
    if sys.platform != "darwin" or swiftc is None or not source.exists():
        return None
    digest = hashlib.sha1(source.read_bytes()).hexdigest()[:10]
    cache = Path.home() / ".cache" / "cyber_ocr" / f"vision_ocr_{digest}"
    if cache.exists():
        return str(cache)
    cache.parent.mkdir(parents=True, exist_ok=True)
    print("首次使用 Vision OCR，正在编译（约 15 秒）...", file=sys.stderr)
    result = _run([swiftc, "-O", "-o", str(cache), str(source)],
                  capture_output=True, text=True, check=False)
    if result.returncode != 0 or not cache.exists():
        print(f"⚠ Vision OCR 编译失败，回退 tesseract: {result.stderr.strip()[:200]}", file=sys.stderr)
        return None
    return str(cache)


def available_langs() -> List[str]:
    cmd = tesseract_cmd()
    if cmd is None:
        return []
    try:
        out = _run([cmd, "--list-langs"], capture_output=True,
                   encoding="utf-8", errors="replace", check=False)
    except OSError:
        return []
    return [ln.strip() for ln in out.stdout.splitlines()[1:] if ln.strip()]


def pick_lang(preferred: str = DEFAULT_LANG) -> Tuple[str, Optional[str]]:
    """tesseract 语言包回落，返回 (语言, 提示信息)"""
    if vision_binary() is not None:
        return preferred, None
    if tesseract_cmd() is None:
        return preferred, f"未检测到 OCR 引擎（tesseract）。{install_hint()}"
    langs = available_langs()
    if not langs:
        return preferred, f"未检测到 tesseract 语言包。{install_hint()}"
    wanted = [p for p in preferred.split("+") if p]
    usable = [p for p in wanted if p in langs]
    missing = [p for p in wanted if p not in langs]
    warning = None
    if missing:
        warning = f"缺少语言包 {missing}，中文识别会退化。{install_hint()}"
        for fallback in ("chi_sim", "eng"):
            if fallback in langs and fallback not in usable:
                usable.append(fallback)
                break
    return ("+".join(usable) if usable else langs[0]), warning


# ------------------ 图片预处理 ------------------
def _prepare(image: Image.Image, invert_dark: bool = False) -> Tuple[Image.Image, float]:
    """灰度化、放大，深色底反相成浅底黑字，提升小字识别率

    深色模式截图反相后更接近引擎训练时的浅底黑字，中文识别率明显提升；
    Vision 对深色底本来就不敏感，因此只给 tesseract 打开 invert_dark。
    """
    gray = image.convert("L")
    if invert_dark and ImageStat.Stat(gray).mean[0] < 128:
        gray = ImageOps.invert(gray)
    scale = 1.0
    if gray.width < MIN_WIDTH:
        scale = MIN_WIDTH / gray.width
        gray = gray.resize((int(gray.width * scale), int(gray.height * scale)), Image.LANCZOS)
    return gray, scale


def _iter_chunks(image: Image.Image):
    """按高度切块（带重叠），返回 (chunk, top) 便于还原纵坐标"""
    height = image.height
    for top in range(0, height, CHUNK_HEIGHT):
        bottom = min(top + CHUNK_HEIGHT + CHUNK_OVERLAP, height)
        yield image.crop((0, top, image.width, bottom)), top
        if bottom >= height:
            break


# ------------------ Vision 后端 ------------------
def _vision_lines(chunk_path: Path, binary: str) -> List[Tuple[str, int, int, int, int]]:
    out = _run([binary, str(chunk_path)], capture_output=True,
               encoding="utf-8", errors="replace", check=False)
    if out.returncode != 0:
        raise RuntimeError(f"Vision OCR 失败: {out.stderr.strip()[:200]}")
    rows = []
    for line in out.stdout.splitlines():
        try:
            item = json.loads(line)
        except ValueError:
            continue
        rows.append((item["text"], item["x"], item["y"], item["w"], item["h"]))
    return rows


def _vision_page(image: Image.Image, scale: float, binary: str, tmp: Path) -> List[Line]:
    lines: List[Line] = []
    for chunk, top in _iter_chunks(image):
        chunk_path = tmp / f"v_{top}.png"
        chunk.save(chunk_path)
        for text, x, y, w, h in _vision_lines(chunk_path, binary):
            left = int(x * chunk.width / scale)
            right = int((x + w) * chunk.width / scale)
            y_top = int((1 - y - h) * chunk.height / scale) + top
            y_bottom = int((1 - y) * chunk.height / scale) + top
            lines.append((text.strip(), left, y_top, right, y_bottom))
        chunk_path.unlink(missing_ok=True)
    return lines


# ------------------ tesseract 后端 ------------------
def _run_tesseract(image_path: Path, lang: str) -> str:
    cmd = tesseract_cmd()
    if cmd is None:
        raise RuntimeError(f"未安装 tesseract。{install_hint()}")
    out = _run([cmd, str(image_path), "stdout", "-l", lang, "--psm", "6", "tsv"],
               capture_output=True, encoding="utf-8", errors="replace", check=False)
    if out.returncode != 0:
        raise RuntimeError(f"tesseract 执行失败: {out.stderr.strip()[:200]}")
    return out.stdout


def _is_cjk(text: str) -> bool:
    return bool(text) and "\u4e00" <= text[0] <= "\u9fff"


def _parse_tsv(tsv: str, y_offset: int, scale: float) -> List[Line]:
    """把 tesseract TSV 输出按行聚合为带坐标的文本行"""
    grouped: dict = {}
    for raw in tsv.splitlines():
        cols = raw.split("\t")
        if len(cols) < 12 or not cols[0].isdigit() or int(cols[0]) != 5:
            continue
        text = cols[11].strip()
        if not text:
            continue
        key = (cols[1], cols[2], cols[3], cols[4])
        left, top = int(cols[6]), int(cols[7])
        width, height = int(cols[8]), int(cols[9])
        item = grouped.setdefault(key, {"text": [], "left": left, "top": top,
                                        "right": left + width, "bottom": top + height})
        item["text"].append(text)
        item["left"] = min(item["left"], left)
        item["top"] = min(item["top"], top)
        item["right"] = max(item["right"], left + width)
        item["bottom"] = max(item["bottom"], top + height)
    lines = []
    for item in grouped.values():
        text = "".join(item["text"]) if _is_cjk(item["text"][0]) else " ".join(item["text"])
        lines.append((text, int(item["left"] / scale), int(item["top"] / scale) + y_offset,
                      int(item["right"] / scale), int(item["bottom"] / scale) + y_offset))
    return lines


def _tesseract_page(image: Image.Image, scale: float, lang: str, tmp: Path) -> List[Line]:
    lines: List[Line] = []
    for chunk, top in _iter_chunks(image):
        chunk_path = tmp / f"t_{top}.png"
        chunk.save(chunk_path)
        lines.extend(_parse_tsv(_run_tesseract(chunk_path, lang), int(top / scale), scale))
        chunk_path.unlink(missing_ok=True)
    return lines


# ------------------ 统一入口 ------------------
def _dedupe(lines: List[Line]) -> List[Line]:
    """重叠区域会重复识别，按 (文本, 纵坐标近似) 去重后按 y 排序"""
    seen = set()
    unique = []
    for line in lines:
        if not line[0]:
            continue
        key = (line[0], line[2] // 8)
        if key in seen:
            continue
        seen.add(key)
        unique.append(line)
    unique.sort(key=lambda item: item[2])
    return unique


def _ocr_page(image: Image.Image, lang: str, binary: Optional[str], tmp: Path) -> Page:
    gray, scale = _prepare(image, invert_dark=binary is None)
    try:
        if binary is not None:
            lines = _vision_page(gray, scale, binary, tmp)
        else:
            lines = _tesseract_page(gray, scale, lang, tmp)
    finally:
        if gray is not image:
            gray.close()
    return _dedupe(lines), int(image.width)


def _cache_file(path: Path) -> Path:
    stamp = path.stat()
    raw = f"{path.resolve()}:{stamp.st_size}:{int(stamp.st_mtime)}".encode()
    cache_dir = Path.home() / ".cache" / "cyber_ocr" / "pages"
    cache_dir.mkdir(parents=True, exist_ok=True)
    return cache_dir / f"{hashlib.sha1(raw).hexdigest()}.json"


def _load_cache(cache: Path) -> Optional[List[Page]]:
    if not cache.exists():
        return None
    try:
        data = json.loads(cache.read_text(encoding="utf-8"))
        return [([tuple(line) for line in page["lines"]], page["width"]) for page in data]
    except (ValueError, KeyError, TypeError):
        return None


def _save_cache(cache: Path, pages: List[Page]) -> None:
    payload = [{"width": width, "lines": [list(line) for line in lines]} for lines, width in pages]
    try:
        cache.write_text(json.dumps(payload, ensure_ascii=False), encoding="utf-8")
    except OSError:
        pass


def ocr_pages(path: Path, lang: str = DEFAULT_LANG) -> List[Page]:
    """对图片（或 PDF）逐页 OCR，返回 [(行列表, 宽), ...]；结果按文件指纹缓存"""
    cache = _cache_file(path)
    cached = _load_cache(cache)
    if cached is not None:
        return cached
    binary = vision_binary()
    pages: List[Page] = []
    with tempfile.TemporaryDirectory() as tmp:
        tmp_path = Path(tmp)
        if path.suffix.lower() == ".pdf":
            images, warning = pdf_to_images(path, tmp_path)
            if warning:
                print(f"⚠ {path.name}: {warning}", file=sys.stderr)
            for image in images:
                try:
                    pages.append(_ocr_page(image, lang, binary, tmp_path))
                finally:
                    image.close()
        else:
            with Image.open(path) as image:
                pages.append(_ocr_page(image.copy(), lang, binary, tmp_path))
    if pages:
        _save_cache(cache, pages)
    return pages


def ocr_image_lines(path: Path, lang: str = DEFAULT_LANG) -> Page:
    """兼容接口：返回第一页的行列表与宽度"""
    pages = ocr_pages(path, lang)
    return pages[0] if pages else ([], 0)


# ------------------ 角色判定 ------------------
def _is_meta(text: str) -> bool:
    return any(pattern.match(text) for pattern in META_PATTERNS)


def _header_cut(lines: List[Line]) -> int:
    """按行高估算并跳过顶部状态栏/联系人名（最多 4 行）"""
    if not lines:
        return 0
    heights = sorted(max(1, line[4] - line[2]) for line in lines)
    limit = heights[len(heights) // 2] * 3
    cut = 0
    for line in lines[:4]:
        if line[2] >= limit:
            break
        cut += 1
    return cut


def _page_body(lines: List[Line]) -> List[Line]:
    """去掉截图头部与时间戳等噪声行"""
    cut = _header_cut(lines)
    return [line for line in lines[cut:] if line[0].strip() and not _is_meta(line[0].strip())]


def _label_turns(body: List[Line]) -> List[Tuple[str, str]]:
    """合并转发记录版式：昵称行 + 内容行交替，或行内 `昵称：内容`"""
    turns: List[Tuple[str, str]] = []
    speaker: Optional[str] = None
    for text, _left, _top, _right, _bottom in body:
        content = text.strip()
        only = SPEAKER_ONLY_RE.match(content)
        if only:
            speaker = only.group(1)
            continue
        inline = LABEL_RE.match(content)
        if inline and inline.group(1).lower() not in URL_LABELS:
            speaker = inline.group(1)
            turns.append((LABEL_ROLE, f"{inline.group(1)}：{inline.group(2)}"))
            continue
        if speaker is not None:
            turns.append((LABEL_ROLE, f"{speaker}：{content}"))
    return turns


def _position_turns(body: List[Line], width: int) -> List[Tuple[str, str]]:
    """普通气泡版式：靠右 margin 更小算 self；极短折行继承上一行角色"""
    turns: List[Tuple[str, str]] = []
    prev_role: Optional[str] = None
    prev_bottom: Optional[int] = None
    prev_height = 0
    for text, left, top, right, bottom in body:
        content = text.strip()
        height = max(1, bottom - top)
        role = "self" if (width - right) < left else "other"
        near_prev = prev_bottom is not None and top - prev_bottom <= prev_height * 1.2
        if prev_role is not None and len(content) <= 3 and near_prev:
            role = prev_role
        turns.append((role, content))
        prev_role, prev_bottom, prev_height = role, bottom, height
    return turns


def lines_to_turns(lines: List[Line], width: int) -> List[Tuple[str, str]]:
    """OCR 文本行 -> (角色, 文本)

    昵称行占比 >= LABEL_PAGE_RATIO 按转发记录解析（label 交给调用方映射），
    否则按气泡左右对齐判定 self / other。
    """
    body = _page_body(lines)
    if not body:
        return []
    speaker_lines = sum(1 for line in body if SPEAKER_ONLY_RE.match(line[0].strip()))
    if speaker_lines / len(body) >= LABEL_PAGE_RATIO:
        return _label_turns(body)
    return _position_turns(body, width)


# ------------------ PDF ------------------
def _dict_int(chunk: bytes, key: bytes) -> Optional[int]:
    match = re.search(key + rb"\s+(\d+)", chunk)
    return int(match.group(1)) if match else None


def _pdf_image_objects(raw: bytes):
    """找 FlateDecode 的 8bit 位图对象；只在 /Subtype /Image 附近窗口解析，避免全文回溯"""
    for match in re.finditer(rb"/Subtype\s*/Image", raw):
        head = raw[max(0, match.start() - 200): match.start() + 1500]
        if b"/FlateDecode" not in head:
            continue
        width = _dict_int(head, rb"/Width")
        height = _dict_int(head, rb"/Height")
        length = _dict_int(head, rb"/Length")
        stream = re.search(rb"stream\r?\n", head)
        if None in (width, height, length) or stream is None:
            continue
        yield width, height, length, max(0, match.start() - 200) + stream.end()


def _image_from_stream(width: int, height: int, length: int, start: int, raw: bytes) -> Optional[Image.Image]:
    if width * height > MAX_PDF_PIXELS:
        return None
    try:
        data = zlib.decompress(raw[start:start + length])
    except zlib.error:
        return None
    channels = len(data) // (width * height)
    mode = {1: "L", 3: "RGB", 4: "CMYK"}.get(channels)
    if mode is None:
        return None
    return Image.frombytes(mode, (width, height), data)


def _extract_pdf_images(pdf_path: Path) -> List[Image.Image]:
    """抽取 PDF 内嵌位图，避免整页渲染丢分辨率"""
    raw = pdf_path.read_bytes()
    images = []
    for width, height, length, start in _pdf_image_objects(raw):
        image = _image_from_stream(width, height, length, start, raw)
        if image is not None:
            images.append(image)
    return images


def pdf_to_images(pdf_path: Path, workdir: Path) -> Tuple[List[Image.Image], Optional[str]]:
    """PDF -> 图片：内嵌位图 > pdftoppm > gs(ghostscript) > sips(macOS)"""
    images = _extract_pdf_images(pdf_path)
    if images:
        return images, None

    def load(pattern: str) -> List[Image.Image]:
        return [Image.open(page) for page in sorted(workdir.glob(pattern))]

    pdftoppm = shutil.which("pdftoppm")
    if pdftoppm:
        _run([pdftoppm, "-r", "200", "-png", str(pdf_path), str(workdir / "page")],
             capture_output=True, check=False)
        loaded = load("page*.png")
        if loaded:
            return loaded, None

    gs = shutil.which("gs")
    if gs:
        _run([gs, "-q", "-dNOPAUSE", "-dSAFER", "-dBATCH", "-sDEVICE=png16m",
              "-r200", f"-sOutputFile={workdir / 'gs'}-%d.png", str(pdf_path)],
             capture_output=True, check=False)
        loaded = load("gs-*.png")
        if loaded:
            return loaded, None

    sips = shutil.which("sips")
    if sips:
        out = workdir / "page1.png"
        _run([sips, "-s", "format", "png", str(pdf_path), "--out", str(out)],
             capture_output=True, check=False)
        if out.exists():
            return [Image.open(out)], "PDF 用 sips 整页渲染，超长截图可能因缩放导致识别率下降"
    return [], f"无法解析 PDF：内嵌位图不可用，且缺少 pdftoppm/gs。{install_hint()}"
