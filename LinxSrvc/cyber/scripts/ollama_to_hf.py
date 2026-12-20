#!/usr/bin/env python3
# scripts/ollama_to_hf.py
"""Ollama / GGUF 与 Hugging Face 双向转换。

默认方向（to-hf）：Ollama 模型或 GGUF 文件 → HF 目录。
反向（to-ollama）：HF 仓库或本地目录 → GGUF → Ollama 模型。
两个方向共用校验、安全命令执行与转换工具定位逻辑。
"""
import os
import sys
import re
import json
import struct
import shutil
import logging
import argparse
import subprocess  # nosec B404
from pathlib import Path

# transformers 按需导入，加快启动速度

# 添加项目根目录到路径
sys.path.append(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

# 全局常量: Ollama blob 文件名（裸 64 位十六进制，或 sha256- 前缀）
SHA256_PATTERN = re.compile(r'^(?:sha256-)?[a-f0-9]{64}$', re.IGNORECASE)

# 系统敏感目录列表 — 禁止 subprocess 传入这些路径
_FORBIDDEN_PATH_PREFIXES = [
    "/etc", "/boot", "/sys", "/proc", "/dev",
]

# 允许执行的程序白名单
_ALLOWED_BINARIES = {
    "echo",
    "git",
    "ollama",
    "python",
    "python3",
}

# 模型名白名单: [registry/][org/]model[:tag]
# 必须排除 ".."、绝对路径与 shell 元字符，
# 形如 "../../etc/passwd:latest" 的输入会造成路径穿越。
_OLLAMA_MODEL_PATTERN = re.compile(
    r'^(?:[A-Za-z0-9._-]+/){0,2}[A-Za-z0-9._-]+(?::[A-Za-z0-9._+-]+)?$'
)

# Hugging Face 仓库名白名单: org/name 或 name
# 这两个值会带 trust_remote_code=True 传给 transformers，必须限定为合法仓库名，
# 避免把任意路径 / URL 交给远程代码加载逻辑。
_HF_REPO_PATTERN = re.compile(r'^[A-Za-z0-9._-]+(?:/[A-Za-z0-9._-]+)?$')


def _validate_safe_path(target):
    """校验路径不指向系统敏感目录，防止意外操作"""
    resolved = Path(target).resolve()
    resolved_str = str(resolved)
    for prefix in _FORBIDDEN_PATH_PREFIXES:
        if resolved_str == prefix or resolved_str.startswith(prefix + os.sep):
            raise ValueError(f"拒绝访问系统敏感路径: {target}")


def _validate_model_name(value, label, pattern):
    """按白名单正则校验模型名，拒绝路径穿越与命令元字符"""
    if not isinstance(value, str) or not value:
        raise ValueError(f"{label}不能为空")
    if not pattern.match(value):
        raise ValueError(
            f"非法的{label}: {value!r}。"
            "只允许字母、数字与 . _ - （Ollama 名可带 registry/org 前缀与 :tag，"
            "HF 仓库名可带 org/ 前缀）"
        )


# 反向转换（HF → GGUF → Ollama）使用的常量
_OUTTYPE_CHOICES = ["f32", "f16", "bf16", "q8_0", "tq1_0", "tq2_0", "auto"]
_PARAM_KEY_PATTERN = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")
_BLOCK_FORBIDDEN = ('"""', "\r", "\n")


def _validate_hf_repo(value):
    """HF 仓库名额外拒绝 '..' 路径段（共享正则的字符类允许点号）。"""
    _validate_model_name(value, "Hugging Face 仓库名", _HF_REPO_PATTERN)
    if ".." in value.split("/"):
        raise ValueError(f"非法的 Hugging Face 仓库名: {value!r}")


def _validate_block(value, label):
    """Modelfile 三引号块不能包含换行或三引号，避免破坏文件结构。"""
    if any(token in value for token in _BLOCK_FORBIDDEN):
        raise ValueError(f"{label}不能包含换行或三引号")


def _resolve_python(value):
    """解析解释器路径：白名单只认 python / python3，且路径必须存在且安全。"""
    candidate = Path(value)
    if candidate.parent == Path("."):
        found = shutil.which(value)
        if found is None:
            raise FileNotFoundError(f"找不到解释器: {value}")
        candidate = Path(found)
    if candidate.name not in ("python", "python3"):
        raise ValueError("--python 必须是名为 python 或 python3 的可执行文件")
    if not candidate.is_file():
        raise FileNotFoundError(f"解释器不是文件: {candidate}")
    _validate_safe_path(candidate)
    # 不跟随软链：venv 的 bin/python 指向 /usr/bin/python3.x，
    # 解析后会因 basename 不在白名单而被 run_command 拒绝。
    return str(candidate.absolute())


def _enable_bundled_gguf():
    """注入 vendored gguf-py，并手动设置 transformers 的 GGUF 版本元数据"""
    gguf_py = Path(__file__).resolve().parent / ".llama-tools" \
        / "llama.cpp" / "gguf-py"
    if not gguf_py.is_dir():
        raise FileNotFoundError(f"找不到 vendored gguf-py: {gguf_py}")
    sys.path.insert(0, str(gguf_py))

    import transformers.utils.import_utils as import_utils
    import_utils._is_gguf_available = True
    import_utils._gguf_version = "0.19.0"


def _validate_cli_args(args):
    """
    入口校验：所有用户可控参数在使用前统一过一遍白名单 / 路径检查

    Raises:
        ValueError: 模型名不合法或路径指向系统敏感目录
        FileNotFoundError: --model-file 不存在
    """
    if args.ollama_model:
        _validate_model_name(args.ollama_model, "Ollama 模型名", _OLLAMA_MODEL_PATTERN)
    if args.hf_model:
        _validate_model_name(args.hf_model, "Hugging Face 模型名", _HF_REPO_PATTERN)
    if args.tokenizer:
        _validate_model_name(args.tokenizer, "tokenizer 名称", _HF_REPO_PATTERN)

    if args.model_file:
        model_file = Path(args.model_file)
        if not model_file.exists():
            raise FileNotFoundError(f"模型文件不存在: {model_file}")
        _validate_safe_path(model_file)

    # 输出目录同样受保护：不允许写到 /etc、/boot 等系统目录
    _validate_safe_path(Path(args.output))


def setup_logging(verbose=False):
    level = logging.DEBUG if verbose else logging.INFO
    logging.basicConfig(
        level=level,
        format='%(asctime)s - %(levelname)s - %(message)s'
    )


def run_command(cmd, cwd=None, capture_output=True):
    """
    运行 shell 命令（仅接受可信输入）

    安全约束:
    - cmd 必须为非空 list[str]，禁止传入用户可控字符串拼接的命令
    - 使用 list 形式确保 shell=False，防止命令注入
    - cwd 若提供则必须为已存在的目录

    Args:
        cmd: 命令列表 (断言为非空 list of str)
        cwd: 工作目录 (可选)
        capture_output: 是否捕获输出

    Returns:
        (returncode, stdout, stderr)

    Raises:
        ValueError: cmd 无效或 cwd 不安全
    """
    if not isinstance(cmd, list) or len(cmd) == 0:
        raise ValueError("cmd 必须为非空的字符串列表")
    if not all(isinstance(arg, str) for arg in cmd):
        raise ValueError("cmd 中所有元素必须为字符串")

    if os.path.basename(cmd[0]) not in _ALLOWED_BINARIES:
        raise ValueError(f"不允许执行的程序: {cmd[0]}")

    if cwd is not None:
        cwd_path = Path(cwd)
        if not cwd_path.is_dir():
            raise ValueError(f"cwd 不是有效目录: {cwd}")
        _validate_safe_path(cwd_path)

    logging.debug(f"执行命令: {' '.join(cmd)}")

    result = subprocess.run(
        cmd,
        cwd=cwd,
        capture_output=capture_output,
        text=True,
        check=False,
        shell=False  # nosec B603
    )

    if result.stdout and logging.getLogger().level <= logging.DEBUG:
        for line in result.stdout.split('\n'):
            if line.strip():
                logging.debug(f"  {line}")

    if result.stderr and logging.getLogger().level <= logging.DEBUG:
        for line in result.stderr.split('\n'):
            if line.strip():
                logging.debug(f"  [stderr] {line}")

    return result.returncode, result.stdout, result.stderr


def install_llama_cpp_converter():
    # 安装 llama.cpp（提供 gguf-py 与 convert_hf_to_gguf.py）
    # 使用脚本所在目录作为基准，避免 CWD 可控时指向恶意路径
    script_dir = Path(__file__).resolve().parent
    tools_dir = script_dir / ".llama-tools"
    converter_dir = tools_dir / "llama.cpp"

    if converter_dir.exists():
        logging.info(f"llama.cpp 已安装在: {converter_dir}")
        return converter_dir

    try:
        logging.info("开始安装 llama.cpp 工具（稀疏浅克隆）...")
        tools_dir.mkdir(parents=True, exist_ok=True)

        repo_url = "https://github.com/ggerganov/llama.cpp"
        # 只保留转换器需要的三个路径；GitHub 支持 blob 过滤，实测约 4.7MB
        sparse_paths = ["gguf-py", "conversion", "convert_hf_to_gguf.py"]
        returncode, _, stderr = run_command(
            ["git", "clone", "--depth", "1", "--filter=blob:none",
             "--sparse", repo_url, str(converter_dir)]
        )
        if returncode == 0:
            returncode, _, stderr = run_command(
                ["git", "-C", str(converter_dir), "sparse-checkout", "set",
                 *sparse_paths]
            )

        if returncode != 0:
            logging.warning(f"稀疏克隆失败({stderr})，退回普通浅克隆")
            shutil.rmtree(converter_dir, ignore_errors=True)
            returncode, _, stderr = run_command(
                ["git", "clone", "--depth", "1", repo_url, str(converter_dir)]
            )

        if returncode != 0:
            logging.error(f"克隆仓库失败: {stderr}")
            return None

        logging.info(f"llama.cpp 已安装到: {converter_dir}")
        return converter_dir

    except Exception as e:
        logging.error(f"安装失败: {e}")
        return None


def _locate_ollama_root():
    """定位本地 Ollama 的模型存储根目录"""
    home = Path.home()

    ollama_roots = [
        home / ".ollama" / "models",
        home / ".cache" / "ollama" / "models",
        Path("/usr/share/ollama/models"),
    ]

    if sys.platform == "darwin":
        ollama_roots.append(home / "Library" / "Application Support" / "ollama" / "models")

    for root_dir in ollama_roots:
        if root_dir.exists():
            logging.info(f"找到 Ollama 模型根目录: {root_dir}")
            return root_dir

    error_msg = "找不到 Ollama 模型存储目录。已尝试的位置:\n"
    error_msg += "\n".join(f"  - {root}" for root in ollama_roots)
    raise FileNotFoundError(error_msg)


def _parse_model_name(ollama_model_name):
    """把 library/model:tag 或 org/model:tag 解析为 (model, tag)"""
    # 解析结果会拼进 manifest 路径, 先按白名单挡掉 ".." 与绝对路径
    _validate_model_name(ollama_model_name, "Ollama 模型名", _OLLAMA_MODEL_PATTERN)
    model_parts = ollama_model_name.split("/")

    if len(model_parts) == 1:
        model_with_tag = model_parts[0]
    elif len(model_parts) == 2:
        model_with_tag = model_parts[1]
    else:
        raise ValueError(f"无法解析模型名称: {ollama_model_name}")

    if ":" in model_with_tag:
        model, tag = model_with_tag.split(":")
    else:
        model, tag = model_with_tag, "latest"

    logging.info(f"解析模型名称 -> 模型: {model}, 标签: {tag}")
    return model, tag


def _locate_manifest(manifest_dir, model, tag):
    """按两种受支持路径格式查找 manifest，返回 (manifest_path, 已尝试路径列表)"""
    possible_manifest_paths = [
        manifest_dir / "registry.ollama.ai" / "library" / model / tag,
        manifest_dir / "library" / model / tag,
    ]

    for path in possible_manifest_paths:
        if path.exists():
            logging.info(f"找到 manifest 文件: {path}")
            return path, possible_manifest_paths

    return None, possible_manifest_paths


def _lookup_model_via_ollama_list(ollama_model_name):
    """manifest 缺失时，回退到 `ollama list` 输出里匹配的完整模型名"""
    logging.info("未找到 manifest 文件，尝试通过 ollama 命令查找...")
    try:
        returncode, stdout, _ = run_command(["ollama", "list"], capture_output=True)
        if returncode != 0 or not stdout:
            return None
        for line in stdout.split('\n'):
            if not line.strip() or line.startswith("NAME"):
                continue
            parts = line.split()
            if parts and ollama_model_name in parts[0]:
                logging.info(f"找到模型: {parts[0]}")
                return parts[0]
    except Exception as e:
        logging.debug(f"ollama list 命令失败: {e}")
    return None


def _detect_file_format(path):
    """按扩展名或文件头判断模型格式，检测失败时回退为 gguf"""
    if path.suffix:
        return path.suffix[1:]
    try:
        return detect_model_format(path)
    except Exception:
        return "gguf"


def find_ollama_model_files(ollama_model_name):
    """
    查找 Ollama 模型在本地存储的模型文件

    Args:
        ollama_model_name: Ollama 模型名称 (如 "llama2", "mistral:7b", "qwen:latest")

    Returns:
        字典，包含模型文件路径和格式信息
    """
    ollama_root = _locate_ollama_root()

    manifest_dir = ollama_root / "manifests"
    if not manifest_dir.exists():
        raise FileNotFoundError(f"Ollama manifest 目录不存在: {manifest_dir}")

    model, tag = _parse_model_name(ollama_model_name)
    manifest_path, possible_manifest_paths = _locate_manifest(manifest_dir, model, tag)

    if manifest_path is None:
        full_name = _lookup_model_via_ollama_list(ollama_model_name)
        if full_name:
            # 用 `ollama list` 返回的完整模型名重新解析
            return find_ollama_model_files(full_name)

        error_msg = f"找不到 Ollama 模型 '{ollama_model_name}'。\n"
        error_msg += f"请确保已使用 'ollama pull {ollama_model_name}' 下载模型。\n"
        error_msg += "已尝试的 manifest 路径:\n"
        error_msg += "\n".join(f"  - {p}" for p in possible_manifest_paths)
        raise FileNotFoundError(error_msg)

    result = _scan_manifest_layers(manifest_path, ollama_root)
    if result is not None:
        return result

    return _scan_blobs_directory(ollama_root)


def _scan_manifest_layers(manifest_path, ollama_root):
    """读取 manifest 并定位第一个真实存在的 blob 文件"""
    try:
        with open(manifest_path, 'r') as f:
            manifest = json.load(f)
    except Exception as e:
        logging.error(f"读取 manifest 失败: {e}")
        import traceback
        logging.debug(traceback.format_exc())
        return None

    logging.info(f"Manifest 内容结构: {list(manifest.keys())}")
    logging.debug(f"完整 manifest 内容: {manifest}")

    if "layers" not in manifest:
        logging.warning("Manifest 文件中未找到 'layers' 字段")
        logging.info(f"Manifest 键: {list(manifest.keys())}")
        if "config" in manifest:
            logging.info("找到 config 字段")
        if "mediaType" in manifest:
            logging.info(f"Media type: {manifest['mediaType']}")
        return None

    layers = manifest["layers"]
    logging.info(f"Manifest 中有 {len(layers)} 个 layers")
    for idx, layer in enumerate(layers):
        digest_full = layer.get("digest", "")
        if not digest_full.startswith("sha256:"):
            logging.debug(f"Layer {idx} 没有 sha256 digest: {digest_full[:20]}")
            continue

        digest_lower = digest_full.split(":")[1].lower()
        # 兼容两种 blob 布局：blobs/sha256/{前两位}/{digest} 与 blobs/sha256-{digest}
        possible_blob_paths = [
            ollama_root / "blobs" / "sha256" / digest_lower[:2] / digest_lower,
            ollama_root / "blobs" / f"sha256-{digest_lower}",
        ]

        for blob_path in possible_blob_paths:
            logging.info(f"检查 blob [{idx}]: {blob_path}")
            if not blob_path.exists():
                logging.debug(f"Blob 文件不存在: {blob_path}")
                continue
            logging.info(f"找到模型文件: {blob_path}")
            return {
                "format": _detect_file_format(blob_path),
                "files": [blob_path],
                "manifest": manifest_path,
            }

    return None


def _collect_blob_files(ollama_root):
    """在 blobs 目录中收集所有可能是模型权重的文件"""
    all_model_files = []

    # 兼容两种 blob 布局：blobs/sha256/{前两位}/{digest} 与 blobs/sha256-{digest}
    for search_dir in (ollama_root / "blobs" / "sha256", ollama_root / "blobs"):
        if not search_dir.exists():
            continue

        if search_dir.name == "sha256":
            for subdir in search_dir.iterdir():
                if not subdir.is_dir():
                    continue
                found = []
                for pattern in ("*.gguf", "*.safetensors", "*.bin", "*.pt"):
                    found.extend(subdir.glob(pattern))
                found.extend(
                    f for f in subdir.iterdir()
                    if f.is_file() and not f.suffix and SHA256_PATTERN.match(f.name.lower())
                )
                all_model_files.extend(found)
        else:
            for blob_file in search_dir.iterdir():
                if not blob_file.is_file() or not blob_file.name.startswith("sha256-"):
                    continue
                if SHA256_PATTERN.match(blob_file.name[7:].lower()):
                    all_model_files.append(blob_file)

    return all_model_files


def _scan_blobs_directory(ollama_root):
    """manifest 无法定位 blob 时，退化为在 blobs 目录中取最新的模型文件"""
    logging.info("在 blobs 目录中搜索模型文件...")

    all_model_files = _collect_blob_files(ollama_root)
    if not all_model_files:
        raise FileNotFoundError(
            f"在 {ollama_root} 中找不到模型文件，已找到 manifest 但无法定位 blob 文件"
        )

    all_model_files.sort(key=lambda x: x.stat().st_mtime, reverse=True)
    latest_file = all_model_files[0]
    file_format = _detect_file_format(latest_file)

    logging.info(f"找到 {len(all_model_files)} 个模型文件，使用最新的: {latest_file}")
    logging.info(f"检测到文件格式: {file_format}")
    return {"format": file_format, "files": [latest_file], "manifest": None}


def find_model_files_in_path(model_dir):
    """
    在指定目录中查找模型权重和配置文件

    Args:
        model_dir: 模型目录路径

    Returns:
        字典，包含模型文件路径信息
    """
    model_dir = Path(model_dir)

    gguf_files = list(model_dir.glob("*.gguf"))
    safetensors_files = list(model_dir.glob("*.safetensors"))
    bin_files = list(model_dir.glob("*.bin"))
    pt_files = list(model_dir.glob("*.pt"))

    if gguf_files:
        logging.info(f"找到 GGUF 格式模型文件: {len(gguf_files)} 个")
        return {"format": "gguf", "files": gguf_files}
    elif safetensors_files:
        logging.info(f"找到 SafeTensors 格式模型文件: {len(safetensors_files)} 个")
        return {"format": "safetensors", "files": safetensors_files}
    elif bin_files:
        logging.info(f"找到 PyTorch Bin 格式模型文件: {len(bin_files)} 个")
        return {"format": "bin", "files": bin_files}
    elif pt_files:
        logging.info(f"找到 PyTorch PT 格式模型文件: {len(pt_files)} 个")
        return {"format": "pt", "files": pt_files}
    else:
        raise FileNotFoundError("未找到支持的模型文件格式 (gguf, safetensors, bin, pt)")


def convert_gguf_to_hf_complete(gguf_path, output_path, hf_model_name=None, tokenizer_name=None, force_install=False):
    """
    完整转换 GGUF → Hugging Face 目录。

    通过 transformers 的 GGUF loader 在进程内反量化并映射权重名，
    再以 config.json + pytorch_model.bin 落盘（无 safetensors 包环境）。
    """
    try:
        from transformers import AutoConfig, AutoTokenizer

        logging.info("开始完整转换 GGUF 模型...")

        gguf_path = Path(gguf_path).resolve()
        output_path = Path(output_path).resolve()
        _validate_safe_path(gguf_path)
        _validate_safe_path(output_path)

        _enable_bundled_gguf()
        from transformers.modeling_gguf_pytorch_utils import load_gguf_checkpoint

        parsed = load_gguf_checkpoint(str(gguf_path), return_tensors=True)
        config_dict = dict(parsed["config"])
        config_dict.pop("_model_name_or_path", None)
        model_type = config_dict.pop("model_type", None)
        if not model_type:
            raise RuntimeError("GGUF 元数据缺少 general.architecture，无法推断模型类型")

        # 有 HF 模型名时以其配置为底，保留 tie_word_embeddings 等 GGUF 不含的字段
        if hf_model_name:
            try:
                base = AutoConfig.from_pretrained(
                    hf_model_name, trust_remote_code=True
                ).to_dict()
                base.update(config_dict)
                config_dict = base
            except Exception as exc:
                logging.warning(f"无法加载 HF 配置 {hf_model_name}: {exc}")
        config = AutoConfig.for_model(model_type, **config_dict)
        if not getattr(config, "architectures", None):
            config.architectures = [f"{model_type.capitalize()}ForCausalLM"]

        output_path.mkdir(parents=True, exist_ok=True)
        config.save_pretrained(str(output_path))
        logging.info(f"配置已保存到: {output_path}")

        # 无 safetensors 包，直接写 torch_bin 权重
        weights = parsed.get("tensors") or {}
        if not weights:
            raise RuntimeError("GGUF 未解析出任何权重张量")
        weights_path = output_path / "pytorch_model.bin"
        import torch
        torch.save(weights, weights_path)
        logging.info(f"权重已保存到: {weights_path} ({len(weights)} 个张量)")

        # tokenizer 优先用显式名称，其次用 HF 模型名
        tokenizer_name = tokenizer_name or hf_model_name
        if tokenizer_name:
            logging.info(f"从 Hugging Face 加载 tokenizer: {tokenizer_name}")
            tokenizer = AutoTokenizer.from_pretrained(
                tokenizer_name, trust_remote_code=True
            )
            tokenizer.save_pretrained(str(output_path))
            logging.info(f"Tokenizer 已保存到: {output_path}")
        else:
            logging.warning("未提供 tokenizer 名称，仅输出配置与权重")

        logging.info(f"完整转换成功！输出目录: {output_path}")

    except Exception as e:
        logging.error(f"GGUF 完整转换失败: {e}")
        raise


def convert_gguf_to_hf(
    gguf_path,
    output_path,
    hf_model_name=None,
    tokenizer_name=None,
    use_full_conversion=True,
    force_install=False
):
    """
    将 GGUF 格式模型转换为 Hugging Face 格式

    Args:
        gguf_path: GGUF 模型文件路径
        output_path: 输出目录路径
        hf_model_name: 对应的 Hugging Face 模型名称（用于加载 tokenizer）
        tokenizer_name: 指定的 tokenizer 名称
        use_full_conversion: 是否使用完整转换（默认 True）
        force_install: 强制重新安装转换工具
    """
    try:
        if use_full_conversion:
            logging.info("使用完整转换模式...")
            convert_gguf_to_hf_complete(
                gguf_path, output_path, hf_model_name, tokenizer_name, force_install
            )
        else:
            logging.info("使用简化转换模式...")
            from transformers import AutoTokenizer

            _enable_bundled_gguf()
            from transformers.modeling_gguf_pytorch_utils import load_gguf_checkpoint

            parsed = load_gguf_checkpoint(str(gguf_path), return_tensors=False)
            model_config = dict(parsed["config"])
            model_config.pop("_model_name_or_path", None)
            model_config.setdefault("architectures", [
                f"{model_config['model_type'].capitalize()}ForCausalLM"
            ])
            logging.info(f"模型配置: {model_config}")

            output_path = Path(output_path)
            output_path.mkdir(parents=True, exist_ok=True)
            with open(output_path / "config.json", "w", encoding="utf-8") as f:
                json.dump(model_config, f, indent=2)

            tokenizer_name = tokenizer_name or hf_model_name
            if tokenizer_name:
                tokenizer = AutoTokenizer.from_pretrained(
                    tokenizer_name, trust_remote_code=True
                )
                tokenizer.save_pretrained(str(output_path))
            else:
                logging.warning("未提供 tokenizer 名称，仅输出配置")

            logging.warning("简化模式未转换模型权重文件。使用 --full-conversion 进行完整转换。")

    except ImportError:
        raise RuntimeError(
            "GGUF 简化转换需要 transformers 与 vendored gguf-py；"
            "请确认 .llama-tools/llama.cpp/gguf-py 存在。"
        ) from None
    except Exception as e:
        logging.error(f"GGUF 转换失败: {e}")
        raise


def convert_safetensors_to_hf(
    model_files,
    output_path,
    hf_model_name=None,
    tokenizer_name=None,
    use_full_conversion=True,
    model_format=None
):
    """
    将 SafeTensors 格式模型转换为 Hugging Face 格式

    Args:
        model_files: SafeTensors 模型文件列表
        output_path: 输出目录路径
        hf_model_name: 对应的 Hugging Face 模型名称
        tokenizer_name: 指定的 tokenizer 名称
        use_full_conversion: 是否使用完整转换（加载模型结构）
    """
    try:
        from transformers import AutoModelForCausalLM, AutoTokenizer, AutoConfig

        logging.info("开始转换 SafeTensors 模型...")

        if tokenizer_name is None:
            tokenizer_name = hf_model_name
        if tokenizer_name is None:
            raise ValueError("需要指定 Hugging Face 模型名称以加载 tokenizer")

        logging.info(f"从 Hugging Face 加载 tokenizer: {tokenizer_name}")
        tokenizer = AutoTokenizer.from_pretrained(tokenizer_name, trust_remote_code=True)

        output_path = Path(output_path)
        output_path.mkdir(parents=True, exist_ok=True)

        if use_full_conversion and hf_model_name:
            logging.info(f"从 Hugging Face 加载模型配置: {hf_model_name}")
            config = AutoConfig.from_pretrained(hf_model_name, trust_remote_code=True)

            # 仅获取配置，不加载权重
            logging.info("加载模型结构...")
            try:
                model = AutoModelForCausalLM.from_pretrained(
                    hf_model_name,
                    config=config,
                    trust_remote_code=True,
                    low_cpu_mem_usage=True  # 减少内存占用
                )
                logging.info(f"模型配置: {model.config.to_dict()}")
            except Exception as e:
                logging.warning(f"无法加载模型结构: {e}，使用基础配置")
                model = None
        else:
            logging.info("使用简化转换模式，仅复制文件...")
            model = None

            if hf_model_name:
                logging.info(f"从 Hugging Face 加载模型配置: {hf_model_name}")
                config = AutoConfig.from_pretrained(hf_model_name, trust_remote_code=True)
            else:
                logging.warning("未指定 Hugging Face 模型名称，尝试从模型文件加载配置...")
                model_path = model_files[0].parent
                config = AutoConfig.from_pretrained(str(model_path), trust_remote_code=True)

        # sha256 命名的 blob 没有合法扩展名，按检测到的格式写成 HF 可加载的文件名
        logging.info(f"复制模型文件到: {output_path}")
        for index, model_file in enumerate(model_files):
            if SHA256_PATTERN.match(model_file.name) or not model_file.suffix:
                fmt = model_format or detect_model_format(model_file)
                if fmt == "safetensors":
                    name = "model.safetensors" if index == 0 else \
                        f"model-{index}.safetensors"
                else:
                    name = "pytorch_model.bin" if index == 0 else \
                        f"pytorch_model-{index}.bin"
                dest = output_path / name
            else:
                dest = output_path / model_file.name
            shutil.copy2(str(model_file), str(dest))
            logging.info(f"已复制: {model_file.name} → {dest.name}")

        logging.info("保存 tokenizer 和配置...")
        tokenizer.save_pretrained(str(output_path))
        config.save_pretrained(str(output_path))

        if model is not None:
            model.config.save_pretrained(str(output_path))
            logging.info(f"模型配置已保存到: {output_path}")

        logging.info(f"转换完成！输出目录: {output_path}")

    except Exception as e:
        logging.error(f"SafeTensors 转换失败: {e}")
        raise


def convert_ollama_model(
    ollama_model_name,
    output_path,
    hf_model_name=None,
    tokenizer_name=None,
    model_format=None,
    use_full_conversion=True,
    force_install=False
):
    """
    将 Ollama 模型转换为 Hugging Face 格式

    Args:
        ollama_model_name: Ollama 模型名称
        output_path: Hugging Face 格式模型输出路径
        hf_model_name: 对应的 Hugging Face 模型名称 (可选)
        tokenizer_name: 指定的 tokenizer 名称 (可选)
        model_format: 指定模型格式 (gguf/safetensors/bin/pt, 自动检测)
        use_full_conversion: 是否使用完整转换 (默认 True)
        force_install: 强制重新安装转换工具
    """
    try:
        logging.info(f"查找 Ollama 模型: {ollama_model_name}")
        model_info = find_ollama_model_files(ollama_model_name)

        if model_format and model_info["format"] != model_format:
            logging.warning(
                f"指定的格式 '{model_format}' 与检测到的格式 '{model_info['format']}' 不一致，"
                f"将尝试从模型目录中查找 {model_format} 文件"
            )
            if "manifest" in model_info and model_info["manifest"]:
                search_dir = model_info["manifest"].parent.parent.parent.parent
                try:
                    format_info = find_model_files_in_path(search_dir)
                    if format_info["format"] == model_format:
                        model_info = format_info
                except FileNotFoundError:
                    pass

        detected_format = model_info["format"]
        model_files = model_info["files"]

        logging.info(f"模型格式: {detected_format}")
        logging.info(f"模型文件: {[str(f) for f in model_files]}")

        if detected_format == "gguf":
            convert_gguf_to_hf(
                model_files[0],
                output_path,
                hf_model_name=hf_model_name,
                tokenizer_name=tokenizer_name,
                use_full_conversion=use_full_conversion,
                force_install=force_install
            )
        elif detected_format in ["safetensors", "bin", "pt"]:
            convert_safetensors_to_hf(
                model_files,
                output_path,
                hf_model_name=hf_model_name,
                tokenizer_name=tokenizer_name,
                use_full_conversion=use_full_conversion,
                model_format=detected_format
            )
        else:
            raise ValueError(f"不支持的模型格式: {detected_format}")

    except Exception as e:
        logging.error(f"转换失败: {e}")
        raise


def _detect_by_magic(path):
    """按文件头识别模型格式；无法识别返回 None。"""
    with open(path, "rb") as f:
        head = f.read(8)

    if head.startswith(b"GGUF"):
        return "gguf"

    # safetensors: 前 8 字节为小端 JSON 头长度，紧随其后是 JSON 元数据
    if len(head) == 8:
        header_len = struct.unpack("<Q", head)[0]
        if 0 < header_len < 100 * 1024 * 1024:
            with open(path, "rb") as f:
                f.seek(8)
                meta_bytes = f.read(header_len)
            try:
                meta = json.loads(meta_bytes.decode("utf-8"))
                if isinstance(meta, dict) and meta:
                    first = next(iter(meta.values()))
                    if isinstance(first, dict) and \
                            {"dtype", "shape", "data_offsets"} <= first.keys():
                        return "safetensors"
            except (ValueError, UnicodeDecodeError):
                pass

    # torch.save 产出可能是 zip 或 pickle 协议 2/4/5
    if head.startswith(b"PK\x03\x04") or head[:2] in \
            (b"\x80\x02", b"\x80\x04", b"\x80\x05"):
        return "bin"

    return None


def detect_model_format(model_file_path):
    """
    检测模型文件格式：先按扩展名，再按文件头。

    sha256 命名的文件（Ollama blob，含 `sha256-` 前缀）没有扩展名，
    一律按文件头判断 gguf / safetensors / bin。
    """
    model_file_path = Path(model_file_path)
    filename = model_file_path.name

    suffix = model_file_path.suffix.lower()
    if suffix in (".gguf", ".safetensors", ".bin", ".pt"):
        return suffix[1:]

    if SHA256_PATTERN.match(filename) or not suffix:
        logging.info("文件名 '%s' 无有效扩展名，按文件头检测格式...", filename)
        detected = _detect_by_magic(model_file_path)
        if detected:
            logging.info("检测为 %s 格式", detected)
            return detected
        raise ValueError(f"无法从文件头识别模型格式: {filename}")

    raise ValueError(f"无法识别的模型文件格式: {filename}")


def convert_model_file(
    model_file_path,
    output_path,
    hf_model_name=None,
    tokenizer_name=None,
    use_full_conversion=True,
    force_install=False
):
    """
    直接转换指定的模型文件到 Hugging Face 格式

    Args:
        model_file_path: 模型文件路径 (GGUF/SafeTensors/BIN/PT/sha256 命名的文件)
        output_path: Hugging Face 格式模型输出路径
        hf_model_name: 对应的 Hugging Face 模型名称 (用于加载 tokenizer 和配置)
        tokenizer_name: 指定的 tokenizer 名称 (可选)
        use_full_conversion: 是否使用完整转换 (GGUF 模型默认启用)
        force_install: 强制重新安装转换工具
    """
    try:
        model_file_path = Path(model_file_path)

        if not model_file_path.exists():
            raise FileNotFoundError(f"模型文件不存在: {model_file_path}")

        model_format = detect_model_format(model_file_path)

        logging.info(f"检测到模型格式: {model_format}")
        logging.info(f"模型文件: {model_file_path}")

        if model_format == "gguf":
            convert_gguf_to_hf(
                model_file_path,
                output_path,
                hf_model_name=hf_model_name,
                tokenizer_name=tokenizer_name,
                use_full_conversion=use_full_conversion,
                force_install=force_install
            )
        elif model_format in ["safetensors", "bin", "pt"]:
            convert_safetensors_to_hf(
                [model_file_path],
                output_path,
                hf_model_name=hf_model_name,
                tokenizer_name=tokenizer_name,
                model_format=model_format
            )
        else:
            raise ValueError(f"不支持的模型格式: {model_format}")

    except Exception as e:
        logging.error(f"转换失败: {e}")
        raise


def _write_modelfile(path, gguf_path, args):
    """按结构化参数生成 Modelfile，不接受用户提供的原始 Modelfile。"""
    lines = [f"FROM {gguf_path}"]
    if args.template:
        lines.extend(["", f'TEMPLATE """{args.template}"""'])
    if args.system:
        lines.extend(["", f'SYSTEM """{args.system}"""'])
    for param in args.parameter:
        key, value = param.split("=", 1)
        lines.append(f"PARAMETER {key} {value}")
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    logging.info("Modelfile 已生成: %s", path)


def _prepare_modelfile(args):
    """在 GGUF 旁生成 Modelfile（--no-create 时也会保留，便于手工导入）。"""
    modelfile = Path(args.outfile).with_suffix(".Modelfile")
    _validate_safe_path(modelfile)
    _write_modelfile(modelfile, args.outfile, args)
    return modelfile


def _validate_to_ollama_args(args):
    """反向转换参数校验：HF 来源、目标模型名、输出 GGUF 与解释器。"""
    if args.hf_model:
        _validate_hf_repo(args.hf_model)
    else:
        hf_dir = Path(args.hf_dir).resolve()
        if not hf_dir.is_dir():
            raise FileNotFoundError(f"HF 模型目录不存在: {hf_dir}")
        _validate_safe_path(hf_dir)
        if not (hf_dir / "config.json").is_file():
            raise FileNotFoundError(f"HF 模型目录缺少 config.json: {hf_dir}")

    if args.remote and not args.hf_model:
        raise ValueError("--remote 只能与 --hf-model 一起使用")

    _validate_model_name(args.ollama_model, "Ollama 模型名", _OLLAMA_MODEL_PATTERN)

    outfile = Path(args.outfile).resolve()
    _validate_safe_path(outfile)
    if outfile.suffix.lower() != ".gguf":
        raise ValueError("--outfile 必须以 .gguf 结尾")
    args.outfile = str(outfile)

    args.python = _resolve_python(args.python)
    if args.system:
        _validate_block(args.system, "--system")
    if args.template:
        _validate_block(args.template, "--template")
    for param in args.parameter:
        parts = param.split("=", 1)
        if len(parts) != 2 or not _PARAM_KEY_PATTERN.match(parts[0]):
            raise ValueError(f"非法的 --parameter: {param!r}，应形如 KEY=VALUE")
        if not parts[1] or any(token in parts[1] for token in _BLOCK_FORBIDDEN):
            raise ValueError(f"非法的 --parameter 值: {param!r}")


def convert_hf_to_gguf_and_ollama(args):
    """反向流程：HF 仓库/目录 → GGUF → Ollama 模型。"""
    converter_dir = install_llama_cpp_converter()
    if converter_dir is None:
        raise RuntimeError("无法定位 llama.cpp 转换工具")

    converter = converter_dir / "convert_hf_to_gguf.py"
    if not converter.is_file():
        raise FileNotFoundError(f"转换脚本不存在: {converter}")

    source = args.hf_model if args.hf_model else str(Path(args.hf_dir).resolve())
    command = [
        args.python, str(converter), source,
        "--outfile", args.outfile,
        "--outtype", args.outtype,
    ]
    if args.remote:
        command.append("--remote")
    if args.verbose:
        command.append("--verbose")

    logging.info("HF → GGUF 转换开始: %s → %s", source, args.outfile)
    returncode, _, stderr = run_command(command)
    if returncode != 0:
        raise RuntimeError(f"convert_hf_to_gguf.py 失败（{returncode}）: {stderr}")

    result = Path(args.outfile)
    if not result.is_file() or result.stat().st_size == 0:
        raise RuntimeError(f"未生成有效的 GGUF 文件: {result}")
    logging.info("GGUF 已生成: %s (%d bytes)", result, result.stat().st_size)

    modelfile = _prepare_modelfile(args)
    if args.no_create:
        logging.info("已跳过 ollama create，可用该文件手工创建模型")
        return modelfile

    returncode, _, stderr = run_command(
        ["ollama", "create", args.ollama_model, "-f", str(modelfile)]
    )
    if returncode != 0:
        raise RuntimeError(f"ollama create 失败（{returncode}）: {stderr}")
    logging.info("Ollama 模型已创建: %s", args.ollama_model)
    return modelfile


def main():
    parser = argparse.ArgumentParser(
        description="Ollama / GGUF 与 Hugging Face 双向转换"
    )

    parser.add_argument(
        "--to-ollama",
        action="store_true",
        help="反向转换：HF 仓库/目录 → GGUF → Ollama 模型"
    )

    source_group = parser.add_mutually_exclusive_group()
    source_group.add_argument(
        "--ollama-model",
        type=str,
        help="Ollama 模型名称 (如 'llama2', 'library/llama2:latest', 'mistral:7b', 'qwen:14b')"
    )
    source_group.add_argument(
        "--model-file",
        type=str,
        help="直接指定模型文件路径 (如 './models/qwen.gguf', './models/model.safetensors')"
    )

    parser.add_argument(
        "--output",
        type=str,
        help="输出目录路径 (Hugging Face 格式，to-hf 模式必填)"
    )
    parser.add_argument(
        "--hf-model",
        type=str,
        help="对应的 Hugging Face 模型名称 (用于加载 tokenizer 和配置)"
    )
    parser.add_argument(
        "--tokenizer",
        type=str,
        help="指定 tokenizer 名称 (覆盖 --hf-model)"
    )
    parser.add_argument(
        "--format",
        type=str,
        choices=["gguf", "safetensors", "bin", "pt"],
        help="指定模型格式 (默认自动检测，仅对 --ollama-model 有效)"
    )
    parser.add_argument(
        "--full-conversion",
        action="store_true",
        default=True,
        help="使用完整转换 (GGUF 模型默认启用)"
    )
    parser.add_argument(
        "--simple-conversion",
        action="store_true",
        help="使用简化转换 (仅保存 tokenizer 和配置，不转换权重)"
    )
    parser.add_argument(
        "--force-install",
        action="store_true",
        help="强制重新安装转换工具"
    )
    parser.add_argument(
        "-v", "--verbose",
        action="store_true",
        help="显示详细日志"
    )

    reverse = parser.add_argument_group("反向转换（--to-ollama）")
    reverse.add_argument(
        "--hf-dir", type=str,
        help="本地 Hugging Face 模型目录（需含 config.json）"
    )
    reverse.add_argument(
        "--remote", action="store_true",
        help="convert_hf_to_gguf.py 远程读取 safetensors，需配合 --hf-model"
    )
    reverse.add_argument(
        "--outfile", type=str,
        help="GGUF 输出文件路径，必须以 .gguf 结尾"
    )
    reverse.add_argument(
        "--outtype", choices=_OUTTYPE_CHOICES, default="auto",
        help="GGUF 张量类型（默认 auto）"
    )
    reverse.add_argument(
        "--python", default=sys.executable,
        help="运行转换脚本的解释器（需为 python / python3，默认当前解释器）"
    )
    reverse.add_argument(
        "--system", help="写入 Modelfile 的 SYSTEM 文本（不含换行）"
    )
    reverse.add_argument(
        "--template", help="写入 Modelfile 的 TEMPLATE 文本（不含换行）"
    )
    reverse.add_argument(
        "--parameter", action="append", default=[], metavar="KEY=VALUE",
        help="写入 Modelfile 的 PARAMETER，可重复指定"
    )
    reverse.add_argument(
        "--no-create", action="store_true",
        help="只产出 GGUF 与 Modelfile，不调用 ollama create"
    )

    args = parser.parse_args()

    # 按方向分别做参数校验，失败直接非零退出，不做任何转换
    try:
        if args.to_ollama:
            _validate_to_ollama_args(args)
        else:
            if not args.ollama_model and not args.model_file:
                parser.error("to-hf 需要 --ollama-model 或 --model-file")
            if not args.output:
                parser.error("to-hf 需要 --output")
            _validate_cli_args(args)
    except (ValueError, FileNotFoundError) as e:
        print(f"参数校验失败: {e}", file=sys.stderr)
        sys.exit(2)

    setup_logging(args.verbose)

    logging.info("=" * 60)
    logging.info("模型双向转换工具")
    logging.info("=" * 60)

    if args.to_ollama:
        try:
            logging.info("方向: Hugging Face → GGUF → Ollama")
            modelfile = convert_hf_to_gguf_and_ollama(args)
            logging.info("=" * 60)
            logging.info("转换完成！GGUF: %s", args.outfile)
            logging.info("Modelfile: %s", modelfile)
            logging.info("=" * 60)
        except Exception as e:
            logging.error(f"转换过程出错: {e}")
            sys.exit(1)
        return

    use_full_conversion = args.full_conversion and not args.simple_conversion

    try:
        if args.model_file:
            convert_model_file(
                args.model_file,
                args.output,
                hf_model_name=args.hf_model,
                tokenizer_name=args.tokenizer,
                use_full_conversion=use_full_conversion,
                force_install=args.force_install
            )
        else:
            convert_ollama_model(
                ollama_model_name=args.ollama_model,
                output_path=args.output,
                hf_model_name=args.hf_model,
                tokenizer_name=args.tokenizer,
                model_format=args.format,
                use_full_conversion=use_full_conversion,
                force_install=args.force_install
            )

        logging.info("=" * 60)
        logging.info("转换完成！")
        logging.info(f"输出目录: {args.output}")
        logging.info("=" * 60)

    except Exception as e:
        logging.error(f"转换过程出错: {e}")
        sys.exit(1)


if __name__ == "__main__":
    main()
