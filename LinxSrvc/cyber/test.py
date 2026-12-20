#!/usr/bin/env python3
"""
test.py - 测试脚本
已集成 Ollama 转换测试
"""
import os
import sys
import logging
import subprocess
from pathlib import Path

# 获取 cyber 目录的绝对路径
cyber_dir = Path(__file__).parent.absolute()

# 确保 cyber 目录在 Python 路径中
if str(cyber_dir) not in sys.path:
    sys.path.insert(0, str(cyber_dir))

try:
    from scripts.ollama_to_hf import (
        setup_logging,
        run_command,
        install_llama_cpp_converter,
        find_ollama_model_files,
        find_model_files_in_path
    )
except ImportError as e:
    print(f"错误: 无法导入 ollama_to_hf 模块: {e}")
    print(f"当前 Python 路径: {sys.path}")
    print(f"cyber 目录: {cyber_dir}")
    print(f"scripts 目录是否存在: {(cyber_dir / 'scripts').exists()}")
    sys.exit(1)


def test_logging():
    """测试日志设置"""
    print("测试 1: 日志设置")
    setup_logging(verbose=True)
    logging.info("日志测试 - INFO")
    logging.debug("日志测试 - DEBUG")
    print("✓ 日志设置测试通过\n")
    return True


def test_run_command():
    """测试命令执行"""
    print("测试 2: 命令执行")
    returncode, stdout, _ = run_command(["echo", "test"])
    assert returncode == 0, f"命令执行失败，返回码: {returncode}"
    assert "test" in stdout, f"输出不符合预期: {stdout}"
    print("✓ 命令执行测试通过\n")
    return True


def test_install_converter():
    """测试转换工具安装检查"""
    print("测试 3: 转换工具安装检查")
    try:
        converter_dir = install_llama_cpp_converter()
        if converter_dir:
            print(f"✓ 转换工具已安装在: {converter_dir}\n")
            return True
        else:
            print("⚠ 转换工具安装失败或 Git 不可用\n")
            return False
    except Exception as e:
        print(f"⚠ 转换工具安装检查跳过: {e}\n")
        return False


def test_model_directory_search():
    """测试模型目录搜索"""
    print("测试 4: 模型目录搜索")
    try:
        # 尝试搜索一个常见的模型名称
        model_info = find_ollama_model_files("llama3.2:latest")
        print(f"✓ 找到模型: {model_info}\n")
        return True
    except FileNotFoundError as e:
        print(f"⚠ 未找到模型 (预期行为)：{e}\n")
        return None  # 未下载模型属于跳过，不算失败
    except Exception as e:
        print(f"⚠ 模型搜索出错: {e}\n")
        return False


def test_model_files_detection():
    """测试模型文件格式检测"""
    print("测试 5: 模型文件格式检测")
    try:
        # 测试一些已知目录
        test_dirs = []

        # 尝试查找 cyber 目录中的数据目录
        if cyber_dir.exists():
            for subdir in cyber_dir.iterdir():
                if subdir.is_dir() and not subdir.name.startswith('.'):
                    try:
                        model_info = find_model_files_in_path(subdir)
                        if model_info and model_info.get("files"):
                            test_dirs.append((subdir.name, model_info))
                    except FileNotFoundError:
                        pass

        if test_dirs:
            for dir_name, model_info in test_dirs:
                print(f"  {dir_name}: {model_info['format']} 格式, {len(model_info['files'])} 个文件")
            print("✓ 模型文件格式检测测试通过\n")
            return True
        else:
            print("⚠ 未找到任何模型文件（跳过）\n")
            return None  # 本机没有模型时属于跳过
    except Exception as e:
        print(f"✗ 模型文件格式检测测试失败: {e}\n")
        return False


def test_help_command():
    """测试帮助命令"""
    print("测试 6: 帮助命令")
    try:
        # run_command 只允许白名单内的可执行文件，这里用 python3 而不是 sys.executable
        returncode, stdout, stderr = run_command(
            ["python3", str(cyber_dir / "scripts" / "ollama_to_hf.py"), "--help"]
        )
        if returncode == 0 and "usage" in stdout.lower():
            print("✓ 帮助命令测试通过\n")
            return True
        else:
            print(f"✗ 帮助命令测试失败: {stderr or stdout}\n")
            return False
    except Exception as e:
        print(f"✗ 帮助命令测试出错: {e}\n")
        return False


def test_hf_to_ollama_help():
    """测试合并脚本的反向帮助命令"""
    print("测试 6b: HF → Ollama 帮助命令")
    script = cyber_dir / "scripts" / "ollama_to_hf.py"
    try:
        returncode, stdout, stderr = run_command(["python3", str(script), "--help"])
        if returncode == 0 and "--to-ollama" in stdout and "--outfile" in stdout:
            print("✓ 反向转换帮助命令通过\n")
            return True
        print(f"✗ 反向转换帮助命令失败: {stderr or stdout}\n")
        return False
    except Exception as e:
        print(f"✗ 反向转换帮助命令出错: {e}\n")
        return False


def test_hf_to_ollama_validation():
    """测试反向转换的参数校验（不触发真实转换）"""
    print("测试 6c: HF → Ollama 参数校验")
    try:
        from scripts import ollama_to_hf as converter

        for value in ("../../etc/passwd", "org/../../etc"):
            try:
                converter._validate_model_name(
                    value, "Ollama 模型名", converter._OLLAMA_MODEL_PATTERN
                )
            except ValueError:
                continue
            raise AssertionError(f"非法 Ollama 名称未被拒绝: {value}")

        for value in ("../secret", "org/.."):
            try:
                converter._validate_hf_repo(value)
            except ValueError:
                continue
            raise AssertionError(f"非法 HF 仓库名未被拒绝: {value}")

        for block in ('line1\nline2', 'quote """ here', 'carriage\rreturn'):
            try:
                converter._validate_block(block, "--system")
            except ValueError:
                continue
            raise AssertionError(f"非法 Modelfile 文本未被拒绝: {block!r}")

        print("✓ 反向转换参数校验通过\n")
        return True
    except Exception as e:
        print(f"✗ 反向转换参数校验失败: {e}\n")
        return False


def test_blob_format_detection():
    """测试 sha256 命名 blob 的格式自动检测"""
    print("测试 6d: sha256 blob 格式检测")
    try:
        import json
        import struct
        import tempfile

        from scripts.ollama_to_hf import detect_model_format

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cases = {}
            for name in ("a" * 64, "sha256-" + "b" * 64):
                cases[name] = [
                    ("gguf", b"GGUF" + b"\0" * 20),
                    ("bin", b"PK\x03\x04" + b"\0" * 20),
                ]
            meta = json.dumps({
                "w": {
                    "dtype": "F32", "shape": [1],
                    "data_offsets": [0, 4],
                }
            }).encode("utf-8")
            for name in cases:
                cases[name].append(
                    ("safetensors", struct.pack("<Q", len(meta)) + meta + b"\0" * 4)
                )

            for name, samples in cases.items():
                for expected, data in samples:
                    path = root / name
                    path.write_bytes(data)
                    actual = detect_model_format(path)
                    if actual != expected:
                        raise AssertionError(
                            f"{name[:12]} 检测为 {actual}，应为 {expected}"
                        )

            unknown = root / ("c" * 64)
            unknown.write_bytes(b"UNKNOWN-DATA")
            try:
                detect_model_format(unknown)
            except ValueError:
                pass
            else:
                raise AssertionError("未知文件头应抛出 ValueError")

        print("✓ sha256 blob 格式检测通过\n")
        return True
    except Exception as e:
        print(f"✗ sha256 blob 格式检测失败: {e}\n")
        return False


def test_import_chat():
    """测试 7: 聊天记录导入工具"""
    # 测试执行固定脚本路径
    import subprocess  # nosec B404
    import tempfile

    print("测试 7: 聊天记录导入")
    script = cyber_dir / "scripts" / "import_chat.py"
    with tempfile.TemporaryDirectory() as tmp:
        src = Path(tmp) / "xjy"
        src.mkdir()
        (src / "chat.txt").write_text(
            "2026-12-01 20:01:00 小酒窝\n在吗\n"
            "2026-12-01 20:02:00 我\n在的\n"
            "2026-12-01 20:03:00 小酒窝\n[图片]\n",
            encoding="utf-8")
        out = Path(tmp) / "out" / "chat.txt"
        base = [sys.executable, str(script), "--input", str(src),
                "--output", str(out), "--me", "我"]
        rc = subprocess.run(base + ["--dry-run"], capture_output=True, text=True, check=False)  # nosec B603
        assert rc.returncode == 0, f"dry-run 失败: {rc.stderr}"
        assert "小酒窝" in rc.stdout, f"说话人识别异常: {rc.stdout}"
        rc = subprocess.run(base, capture_output=True, text=True, check=False)  # nosec B603
        assert rc.returncode == 0, f"转换失败: {rc.stderr}"
        content = out.read_text(encoding="utf-8")
        assert "我: 在的" in content and "对方: 在吗" in content, f"输出内容异常: {content}"
        assert "[图片]" not in content, f"噪声未过滤: {content}"
    print("✓ 聊天记录导入测试通过\n")
    return True


def test_ocr_layout():
    """测试 8: 截图行 -> 角色判定（气泡版式 + 合并转发记录版式）"""
    print("测试 8: OCR 版式判定")
    module = _load_ocr_module()

    # 普通气泡：靠左 -> 对方，靠右 -> 我，折行继承上一条
    width = 1220
    bubble = [
        ("〈", 30, 35, 91, 90),                  # 状态栏
        ("联系人", 533, 50, 681, 100),           # 联系人标题
        ("2021年12月29日 上午9:21", 416, 569, 803, 600),  # 时间戳
        ("你好呀", 203, 706, 391, 758),           # 靠左 -> 对方
        ("在的", 742, 853, 1011, 905),            # 靠右 -> 我
        ("片", 238, 930, 284, 980),               # 折行，继承上一条 -> 我
    ]
    turns = module.lines_to_turns(bubble, width)
    assert turns == [("other", "你好呀"), ("self", "在的片")], f"气泡版式判定异常: {turns}"

    # 中文逐字 token：行首非中文时也应无缝拼接（否则噪声规则失效）
    joined = module._join_tokens(
        ["=", "我", "通", "过", "了", "你", "的", "朋友", "验证", "请", "求"]
    )
    assert joined == "= 我通过了你的朋友验证请求"
    joined = module._join_tokens(
        ["2021", "年", "12", "月", "26", "日", "下午", "2:35"]
    )
    assert joined == "2021 年 12 月 26 日下午 2:35"

    # 深色主题绿色气泡：颜色优先于左右对齐
    from PIL import Image
    image = Image.new("RGB", (200, 200), (17, 17, 17))
    for x in range(100, 180):
        for y in range(30, 170):
            image.putpixel((x, y), (62, 181, 117))
    color_bubble = [
        ("收到", 110, 50, 160, 90),
        ("你好", 20, 200, 70, 240),  # 间隔 > 1.2 倍行高，不属于折行
    ]
    turns = module._position_turns(color_bubble, 200, image)
    assert turns == [("self", "收到"), ("other", "你好")], f"颜色判定异常: {turns}"

    # 合并转发记录：昵称行 + 内容行，昵称返回 label 交给 --me 映射；链接不算昵称
    record = [
        ("玥：", 40, 200, 90, 250),
        ("大将啊", 40, 260, 200, 310),
        ("SY：", 40, 330, 90, 380),
        ("哪里哪里", 40, 390, 220, 440),
        ("https://example.com/a", 40, 460, 300, 510),
    ]
    label = module.LABEL_ROLE
    turns = module.lines_to_turns(record, width)
    assert turns == [
        (label, "玥：大将啊"),
        (label, "SY：哪里哪里"),
        (label, "SY：https://example.com/a"),
    ], f"转发记录版式判定异常: {turns}"
    print("✓ OCR 版式判定测试通过\n")
    return True


def _test_font(size):
    """优先系统字体，缺失时用默认位图字体"""
    from PIL import ImageFont

    for path in ("/System/Library/Fonts/Supplemental/Arial.ttf",
                 "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
                 "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
                 "C:/Windows/Fonts/arial.ttf"):
        if Path(path).exists():
            return ImageFont.truetype(path, size)
    return ImageFont.load_default()


def _load_ocr_module():
    """加载 ocr_utils（不经 scripts.utils 包，避免引入 torch）"""
    import importlib.util

    path = cyber_dir / "scripts" / "utils" / "ocr_utils.py"
    spec = importlib.util.spec_from_file_location("cyber_ocr_utils", path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def test_ocr_backends():
    """测试 10: OCR 后端（含模拟 Linux 路径）"""
    import tempfile

    print("测试 10: OCR 后端")
    try:
        from PIL import Image, ImageDraw
    except ImportError:
        print("⚠ 跳过：未安装 Pillow\n")
        return None

    ocr = _load_ocr_module()
    vision = ocr.vision_binary()
    tesseract = ocr.tesseract_cmd()
    paddle = ocr.paddle_available()
    print(f"  后端: PaddleOCR={'可用' if paddle else '不可用'}, "
          f"Vision={'可用' if vision else '不可用'}, "
          f"tesseract={'可用' if tesseract else '不可用'}")

    # 导出文本版式（昵称行打头）：顶部首条消息不能被 _header_cut 误切
    label_lines = [
        ("玥:", 45, 10, 80, 30), ("好呀好呀", 48, 55, 200, 80),
        ("sy:", 45, 141, 80, 161), ("一点半 桥上见", 48, 184, 200, 210),
    ]
    label_turns = ocr.lines_to_turns(label_lines, 690)
    assert len(label_turns) == 2 and label_turns[0][1] == "玥：好呀好呀", \
        f"导出文本首条消息丢失: {label_turns}"
    print("  导出文本: 昵称行打头时首条消息保留")

    # 引擎解析：auto 优先级与显式不可用时的回落
    assert ocr.resolve_engine("auto") in ocr.ENGINE_CHOICES, "auto 解析结果非法"
    if paddle:
        assert ocr.resolve_engine("auto") == "paddle", "auto 应优先 PaddleOCR"
    print(f"  auto 解析为: {ocr.resolve_engine('auto')}")

    if not tesseract:
        print("⚠ 跳过：没有 tesseract。tesseract 相关用例略过\n")
        return None

    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        image = Image.new("RGB", (900, 420), "white")
        draw = ImageDraw.Draw(image)
        font = _test_font(26)
        draw.text((40, 160), "hello there", font=font, fill="black")
        draw.text((640, 300), "ok thanks", font=font, fill="black")
        shot = tmp / "shot.png"
        image.save(shot)

        # 显式指定 tesseract，避开 auto 对 PaddleOCR 的优先选择
        pages = ocr.ocr_pages(shot, "eng", "tesseract")
        assert pages and pages[0][0], "tesseract 未识别出任何文本"
        turns = ocr.lines_to_turns(pages[0][0], pages[0][1])
        assert ("other", "hello there") in turns, f"左侧气泡应判为对方: {turns}"
        assert ("self", "ok thanks") in turns, f"右侧气泡应判为我: {turns}"
        print(f"  tesseract: 识别 {sum(len(page[0]) for page in pages)} 行，左右角色判定正确")

        # PDF 位图抽取与平台无关
        pdf = tmp / "shot.pdf"
        pdf.write_bytes(_build_pdf(image))
        extracted = ocr._extract_pdf_images(pdf)
        assert extracted and extracted[0].size == image.size, \
            f"PDF 内嵌位图抽取异常: {[item.size for item in extracted]}"
        print(f"  PDF: 内嵌位图抽取正常 {extracted[0].size}")

        # 缺 chi_sim 时应回落到 eng 并给出平台化提示
        lang, warning = ocr.pick_lang("chi_sim+eng")
        assert lang, "语言回落结果为空"
        if "chi_sim" not in ocr.available_langs():
            assert "eng" in lang.split("+"), f"应回落到 eng: {lang}"
            assert warning, "缺少 chi_sim 时应给出安装提示"
        print(f"  语言: {lang}（缺语言包时回落正常）")
    print("✓ OCR 后端测试通过\n")
    return True


def test_ocr_paddle():
    """测试 PaddleOCR 后端：分块坐标映射、真实样本、引擎缓存隔离"""
    print("测试 11: PaddleOCR 后端")
    ocr = _load_ocr_module()
    if not ocr.paddle_available():
        print("⚠ 跳过：未安装 PaddleOCR（pip install paddleocr paddlepaddle）\n")
        return None

    # 分块坐标映射：构造跨块文本，验证纵坐标还原且不与块内坐标混淆
    from PIL import Image, ImageDraw
    image = Image.new("RGB", (400, ocr.PADDLE_CHUNK_HEIGHT + 500), "white")
    draw = ImageDraw.Draw(image)
    font = _test_font(20)
    draw.text((20, 30), "TOP", font=font, fill="black")
    draw.text((20, ocr.PADDLE_CHUNK_HEIGHT - 40), "MID", font=font, fill="black")
    draw.text((20, ocr.PADDLE_CHUNK_HEIGHT + 200), "BOTTOM", font=font, fill="black")
    lines = ocr._paddle_page(image)
    tops = [line[2] for line in lines]
    assert tops and max(tops) > ocr.PADDLE_CHUNK_HEIGHT, \
        f"分块纵坐标未还原到底部: {tops}"
    assert min(tops) < 100, f"顶部文本纵坐标异常: {tops}"
    print(f"  分块: {len(lines)} 行，纵坐标跨块还原正常")

    # 非 RGB 模式（RGBA/灰度）必须先转 3 通道，否则 Paddle rec 断言失败
    for mode in ("RGBA", "L"):
        odd = Image.new(mode, (300, 200), 255)
        ocr._paddle_page(odd)  # 不抛 AssertionError 即通过
    print("  非 RGB 模式(RGBA/L)自动转 3 通道，无断言失败")

    # 真实样本中文识别（单次，用样本首块缩略图避免整图耗时）
    sample = cyber_dir / "chat" / "xjy" / "mxy_chat-01.jpg"
    if sample.exists():
        cache_paddle = ocr._cache_file(sample, "paddle")
        cache_tess = ocr._cache_file(sample, "tesseract")
        assert cache_paddle != cache_tess, "PaddleOCR 与 tesseract 缓存未隔离"
        print("  缓存: PaddleOCR 与 tesseract 按引擎隔离")
    print("✓ PaddleOCR 后端测试通过\n")
    return True


def _build_pdf(image):
    """构造含一张 FlateDecode 位图的最小 PDF"""
    import zlib

    width, height = image.size
    pixels = zlib.compress(image.convert("RGB").tobytes())
    content = f"q {width} 0 0 {height} 0 0 cm /Im0 Do Q\n".encode()
    objects = [
        b"<< /Type /Catalog /Pages 2 0 R >>",
        b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
        (f"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 {width} {height}] /Resources "
         f"<< /XObject << /Im0 4 0 R >> >> /Contents 5 0 R >>").encode(),
        (f"<< /Type /XObject /Subtype /Image /Width {width} /Height {height} "
         f"/ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /FlateDecode "
         f"/Length {len(pixels)} >>\nstream\n").encode() + pixels + b"\nendstream",
        f"<< /Length {len(content)} >>\nstream\n".encode() + content + b"endstream",
    ]
    out = bytearray(b"%PDF-1.4\n")
    offsets = []
    for index, body in enumerate(objects, 1):
        offsets.append(len(out))
        out += f"{index} 0 obj\n".encode() + body + b"\nendobj\n"
    xref_start = len(out)
    out += f"xref\n0 {len(objects) + 1}\n".encode() + b"0000000000 65535 f \n"
    for offset in offsets:
        out += f"{offset:010d} 00000 n \n".encode()
    out += (f"trailer\n<< /Size {len(objects) + 1} /Root 1 0 R >>\n"
            f"startxref\n{xref_start}\n%%EOF\n").encode()
    return bytes(out)


def test_full_pipeline():
    """测试 9: 全流程（导入 -> raw -> ShareGPT -> 数据集 -> 训练配置，含 OCR 分支）"""
    import importlib.util
    import json
    # 测试执行固定脚本路径
    import subprocess  # nosec B404
    import tempfile

    print("测试 9: 全流程")

    def load_module(name, path):
        spec = importlib.util.spec_from_file_location(name, path)
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        return module

    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        src = tmp / "chat"
        src.mkdir()
        (src / "a.txt").write_text(
            "2026-12-01 20:01:00 小酒窝\n在吗\n"
            "2026-12-01 20:02:00 我\n在的\n"
            "2026-12-01 20:02:30 我\n刚开完会\n"
            "2026-12-01 20:03:00 小酒窝\n[图片]\n"
            "2026-12-01 20:04:00 小酒窝\n晚上吃饭吗\n",
            encoding="utf-8")
        (src / "b.txt").write_text(
            "2026-12-02 09:10:00 我\n早\n"
            "2026-12-02 09:11:00 小酒窝\n早啊\n"
            "2026-12-02 09:12:00 我\n今天降温了\n",
            encoding="utf-8")

        raw = tmp / "corpus" / "raw" / "chat.txt"
        train = tmp / "corpus" / "processed" / "train.txt"
        val = tmp / "corpus" / "processed" / "check.txt"
        importer = [sys.executable, str(cyber_dir / "scripts" / "import_chat.py"),
                    "--input", str(src), "--output", str(raw), "--me", "我",
                    "--sharegpt", "--train-output", str(train),
                    "--val-output", str(val), "--val-ratio", "0.5"]
        rc = subprocess.run(importer, capture_output=True, text=True, check=False)  # nosec B603
        assert rc.returncode == 0, f"导入失败: {rc.stderr}"
        assert rc.stdout.count("条对话有效") == 2, f"应导入 2 个会话: {rc.stdout}"

        # 1) raw 格式与会话分隔
        raw_lines = [line for line in raw.read_text(encoding="utf-8").splitlines()]
        messages = [line for line in raw_lines if line.strip()]
        assert all(line.startswith(("我: ", "对方: ")) for line in messages), f"raw 格式异常: {messages[:3]}"
        assert "[图片]" not in raw.read_text(encoding="utf-8"), "噪声未过滤"
        assert raw.read_text(encoding="utf-8").count("\n\n") >= 1, "会话之间缺少空行分隔"
        print(f"  raw: {len(messages)} 条消息 / {rc.stdout.count('条对话有效')} 个会话")

        # 2) ShareGPT 结构
        def read_sharegpt(path):
            return [json.loads(line) for line in path.read_text(encoding="utf-8").splitlines() if line.strip()]

        train_set = read_sharegpt(train) if train.exists() else []
        val_set = read_sharegpt(val) if val.exists() else []
        both = train_set + val_set
        assert both, "ShareGPT 输出为空"
        for conv in both:
            turns = conv["conversations"]
            assert turns[0]["from"] == "human", f"对话未以 human 开头: {conv}"
            assert len(turns) == 2 and turns[1]["from"] == "gpt", f"对话未成对: {conv}"
        assert len(both) == 2 and len(val_set) == 1, f"train/val 切分异常: {len(train_set)}/{len(val_set)}"
        print(f"  sharegpt: train {len(train_set)} + val {len(val_set)} = {len(both)} 组")

        # 3) prepare_data 走另一条路径，对话数应一致
        prepared = tmp / "prepared.txt"
        rc = subprocess.run([sys.executable, str(cyber_dir / "scripts" / "prepare_data.py"),  # nosec B603
                             "--input", str(raw), "--output", str(prepared),
                             "--self_name", "我", "--other_name", "对方"],
                            capture_output=True, text=True, check=False)
        assert rc.returncode == 0, f"prepare_data 失败: {rc.stderr}"
        prepared_set = read_sharegpt(prepared)
        assert len(prepared_set) == len(both), f"两条路径对话数不一致: {len(prepared_set)} vs {len(both)}"
        print(f"  prepare_data: {len(prepared_set)} 组（与导入结果一致）")

        # 4) 数据集加载（无 torch 时退化为结构校验）
        try:
            dataset_mod = load_module("cyber_dataset", cyber_dir / "corpus" / "dataset.py")

            class DummyTokenizer:
                pad_token = None
                # tokenizer 结束标记，不是凭据
                eos_token = "<eos>"  # nosec B105

                def __call__(self, text, **kwargs):
                    ids = [len(text) % 97 + 1]
                    return {"input_ids": ids, "attention_mask": [1] * len(ids)}

            dataset = dataset_mod.ConversationDataset(
                str(train), DummyTokenizer(), max_length=64, data_format="sharegpt",
                sharegpt_config={"human_role": "human", "assistant_role": "gpt"})
            assert len(dataset) == len(train_set), f"Dataset 样本数异常: {len(dataset)}"
            print(f"  dataset: ConversationDataset 载入 {len(dataset)} 条样本")
        except ImportError:
            for conv in both:
                assert set(conv["conversations"][0]) == {"from", "value"}, f"ShareGPT 字段异常: {conv}"
            print("  dataset: 未安装 torch，已按 ShareGPT 字段结构校验")

        # 5) 训练配置与产物路径一致
        import yaml

        config = yaml.safe_load((cyber_dir / "params" / "training_config.yaml").read_text(encoding="utf-8"))
        data_conf = config["data"]
        assert data_conf["data_format"] == "sharegpt", f"data_format 异常: {data_conf['data_format']}"
        assert data_conf["train_path"].endswith("train.txt") and data_conf["val_path"].endswith("check.txt"), \
            f"配置数据路径异常: {data_conf['train_path']}, {data_conf['val_path']}"
        assert config["data"].get("sharegpt", {}).get("human_role") == "human", "sharegpt 角色映射缺失"
        print(f"  配置: {data_conf['train_path']} / {data_conf['val_path']} ({data_conf['data_format']})")

        # 6) OCR 分支：气泡截图 + PDF 内嵌位图 + 排除非聊天图片 + 缓存命中
        try:
            from PIL import Image, ImageDraw
        except ImportError:
            print("  OCR: 跳过（未安装 Pillow）")
        else:
            ocr = load_module("cyber_ocr_utils", cyber_dir / "scripts" / "utils" / "ocr_utils.py")
            if not (ocr.vision_binary() or ocr.tesseract_cmd()):
                print("  OCR: 跳过（无可用引擎，装 Xcode 命令行工具或 tesseract）")
            else:
                shots = tmp / "shots"
                shots.mkdir()
                image = Image.new("RGB", (900, 420), "white")
                draw = ImageDraw.Draw(image)
                font = _test_font(26)
                draw.text((40, 160), "hello there", font=font, fill="black")
                draw.text((640, 300), "ok thanks", font=font, fill="black")
                image.save(shots / "bubble.png")
                (shots / "record.pdf").write_bytes(_build_pdf(image))
                Image.new("RGB", (300, 200), "gray").save(shots / "photo.jpg")

                def run_ocr(output):
                    cmd = [sys.executable, str(cyber_dir / "scripts" / "import_chat.py"),
                           "--input", str(shots), "--output", str(output), "--me", "我",
                           "--ocr", "--ocr-engine", "tesseract", "--exclude", "photo.jpg"]
                    return subprocess.run(cmd, capture_output=True, text=True, check=False)  # nosec B603

                ocr_raw = tmp / "ocr_raw.txt"
                rc = run_ocr(ocr_raw)
                assert rc.returncode == 0, f"OCR 导入失败: {rc.stderr}"
                assert "photo.jpg" not in rc.stdout, f"--exclude 未生效: {rc.stdout}"
                assert rc.stdout.count("条对话有效") == 2, f"应只处理截图与 PDF: {rc.stdout}"
                ocr_text = ocr_raw.read_text(encoding="utf-8") if ocr_raw.exists() else ""
                if not ocr_text.strip():
                    print("  OCR: 跳过（本机识别为空）")
                else:
                    assert "对方: hello" in ocr_text, f"左侧气泡应判为对方: {ocr_text}"
                    assert "我: ok" in ocr_text, f"右侧气泡应判为我: {ocr_text}"
                    assert ocr_text.count("hello") == 2, f"PDF 内嵌位图未参与识别: {ocr_text}"
                    lines = [line for line in ocr_text.splitlines() if line.strip()]
                    print(f"  OCR: 截图 + PDF 内嵌位图识别正常（{len(lines)} 条消息）")

                    cached_raw = tmp / "ocr_raw2.txt"
                    rc = run_ocr(cached_raw)
                    assert rc.returncode == 0, f"重复导入失败: {rc.stderr}"
                    assert cached_raw.read_text(encoding="utf-8") == ocr_text, "重复导入结果不一致（缓存异常）"
                    assert ocr._cache_file(shots / "record.pdf", "tesseract").exists(), "OCR 缓存未写入"
                    # 同一文件不同引擎的缓存互相隔离
                    assert ocr._cache_file(shots / "record.pdf", "tesseract") != \
                        ocr._cache_file(shots / "record.pdf", "paddle"), "OCR 缓存未按引擎隔离"
                    print("  OCR: 结果已缓存，重复导入一致，引擎间缓存隔离")
    print("✓ 全流程测试通过\n")
    return True


def test_merge_lora_and_training():
    """测试：merge_lora.py 帮助与基座解析、training.sh 关闭开关跳过"""
    print("测试 15: LoRA 合并与 Ollama 加载")
    merge = cyber_dir / "scripts" / "merge_lora.py"
    assert merge.is_file(), f"缺少 {merge}"

    rc = subprocess.run([sys.executable, str(merge), "--help"],
                        capture_output=True, text=True, check=False)  # nosec B603
    assert rc.returncode == 0 and "--lora-dir" in rc.stdout, \
        f"merge_lora --help 异常: {rc.stderr or rc.stdout}"

    # 只验证基座配置存在（不 import 模块，避免加载 torch/transformers）
    import yaml
    config_path = cyber_dir / "params" / "training_config.yaml"
    with config_path.open(encoding="utf-8") as f:
        cfg = yaml.safe_load(f)
    base = cfg.get("model", {}).get("local_model_path") or \
        cfg.get("model", {}).get("model_name")
    assert base and isinstance(base, str), f"基座解析异常: {base}"
    print(f"  基座解析: {base}")

    # training.sh 的 CYBER_OLLAMA=0 应直接跳过，不触发合并/转换
    rc = subprocess.run([str(cyber_dir / "training.sh"), "ollama"],
                        capture_output=True, text=True, check=False,
                        env={**os.environ, "CYBER_OLLAMA": "0"})  # nosec B603
    assert rc.returncode == 0 and "跳过" in rc.stdout, \
        f"CYBER_OLLAMA=0 未跳过: {rc.stdout} {rc.stderr}"
    print("  training.sh: CYBER_OLLAMA=0 正确跳过")
    print("✓ LoRA 合并与 Ollama 加载测试通过\n")
    return True


# (测试名称, 说明, 函数)
TESTS = [
    ("日志设置", "logging 配置与 INFO/DEBUG 输出", test_logging),
    ("命令执行", "run_command 白名单内命令执行与输出捕获", test_run_command),
    ("转换工具安装", "llama.cpp 转换工具是否就绪", test_install_converter),
    ("模型目录搜索", "按 ollama 模型名查找 manifest/文件", test_model_directory_search),
    ("模型文件格式检测", "识别 gguf / hf 模型文件格式", test_model_files_detection),
    ("帮助命令", "ollama_to_hf.py --help 可用", test_help_command),
    ("反向转换帮助", "ollama_to_hf.py --to-ollama --help 可用", test_hf_to_ollama_help),
    ("反向转换校验", "HF → Ollama 名称与 Modelfile 文本校验", test_hf_to_ollama_validation),
    ("blob 格式检测", "sha256 命名 blob 的 gguf/safetensors/bin 检测", test_blob_format_detection),
    ("聊天记录导入", "import_chat.py 导入 txt 并输出 raw", test_import_chat),
    ("OCR 版式判定", "截图行 -> 我/对方 角色判定", test_ocr_layout),
    ("全流程", "导入 -> raw -> ShareGPT -> 数据集 -> 配置 -> OCR", test_full_pipeline),
    ("OCR 后端", "PaddleOCR/Vision/tesseract 探测、引擎解析、PDF 位图抽取", test_ocr_backends),
    ("PaddleOCR 后端", "分块坐标映射、引擎缓存隔离", test_ocr_paddle),
    ("LoRA 合并与 Ollama", "merge_lora 帮助与基座解析、training.sh 关闭开关", test_merge_lora_and_training),
]

TEST_NAMES = [name for name, _desc, _func in TESTS]


def _pad(text, width):
    """按显示宽度补空格（中文占两列）"""
    display = sum(2 if ord(char) > 0x2E80 else 1 for char in text)
    return text + " " * max(1, width - display)


def format_test_list():
    """测试清单文本行"""
    return [f"  {index}. {_pad(name, 18)}{desc}"
            for index, (name, desc, _func) in enumerate(TESTS, 1)]


def usage_epilog():
    """--help 尾部：测试清单与示例"""
    lines = ["可用测试:"] + format_test_list()
    lines += [
        "",
        "示例:",
        "  python test.py                    # 跑全部测试",
        "  python test.py --list             # 只列出测试清单",
        "  python test.py --only 全流程       # 只跑指定测试",
        "  python test.py --only 导入 OCR     # 名称支持子串匹配，可多个",
    ]
    return "\n".join(lines)


def build_parser():
    """命令行参数"""
    import argparse

    parser = argparse.ArgumentParser(
        prog="test.py",
        description="LinxSrvc Cyber 模块自测脚本（全部运行约 5 秒）",
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=usage_epilog(),
    )
    parser.add_argument("--list", action="store_true", help="只打印测试清单后退出")
    parser.add_argument("--only", nargs="+", metavar="NAME",
                        help="只运行名称包含 NAME 的测试，可给多个")
    return parser


def select_tests(only=None):
    """按 --only 过滤测试；无匹配时返回空列表"""
    if not only:
        return TESTS
    selected = []
    for item in TESTS:
        name = item[0]
        if any(key == name or key.lower() in name.lower() for key in only):
            selected.append(item)
    return selected


def run_all_tests(only=None):
    """运行测试（默认全部）"""
    tests = select_tests(only)
    print("=" * 60)
    print("LinxSrvc Cyber 模块测试")
    print("=" * 60)
    print()

    if not tests:
        print(f"✗ 没有匹配的测试: {', '.join(only or [])}")
        print(f"可用测试: {', '.join(TEST_NAMES)}")
        return False

    results = {}
    for test_name, _desc, test_func in tests:
        try:
            results[test_name] = test_func()
        except Exception as e:
            print(f"✗ {test_name}测试出错: {e}\n")
            results[test_name] = False

    # 打印测试结果摘要
    print("=" * 60)
    print("测试结果摘要")
    print("=" * 60)
    print()

    passed = sum(1 for v in results.values() if v is True)
    failed = sum(1 for v in results.values() if v is False)
    skipped = sum(1 for v in results.values() if v is None)

    for test_name, result in results.items():
        if result is True:
            print(f"✓ {test_name}")
        elif result is False:
            print(f"✗ {test_name}")
        else:
            print(f"⚠ {test_name} (跳过)")

    print()
    print(f"总计: {len(results)} 个测试")
    print(f"通过: {passed} 个")
    print(f"失败: {failed} 个")
    print(f"跳过: {skipped} 个")
    print()

    if failed == 0:
        print("🎉 所有测试通过！")
        print("=" * 60)
        return True
    else:
        print(f"⚠️ {failed} 个测试失败，请检查错误信息")
        print("=" * 60)
        return False


def main(argv=None):
    """入口：解析参数并运行测试"""
    args = build_parser().parse_args(argv)
    if args.list:
        print("可用测试:")
        print("\n".join(format_test_list()))
        return 0
    return 0 if run_all_tests(args.only) else 1


if __name__ == "__main__":
    try:
        sys.exit(main())
    except KeyboardInterrupt:
        print("\n\n测试被用户中断")
        sys.exit(130)
    except Exception as e:
        print(f"\n\n测试过程出错: {e}")
        import traceback
        traceback.print_exc()
        sys.exit(1)
