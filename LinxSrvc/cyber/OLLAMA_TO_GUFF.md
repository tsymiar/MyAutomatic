---
title: Ollama / GGUF ↔ Hugging Face 转换工具
---

`scripts/ollama_to_hf.py` 是一个双向转换工具：

- 默认方向（to-hf）：Ollama 模型或 GGUF / safetensors / bin / pt 文件 →
  Hugging Face 目录，支持完整权重转换与简化配置转换。
- 反向（`--to-ollama`）：Hugging Face 仓库或本地目录 → GGUF → Ollama 模型。

## 依赖

```bash
pip install -r requirements.txt
```

完整转换用 vendored 的 `gguf-py`（`.llama-tools/llama.cpp/gguf-py`）
加 transformers 的 GGUF loader，不需要 `llama-cpp-python`。
当前环境没有 `safetensors` 包，完整模式产出 `pytorch_model.bin`。

## to-hf：Ollama / 模型文件 → Hugging Face

通过 Ollama 模型名转换：

```bash
python scripts/ollama_to_hf.py \
  --ollama-model qwen3.5:4b \
  --output models/hf/qwen \
  --hf-model Qwen/Qwen-7B
```

直接转换模型文件：

```bash
python scripts/ollama_to_hf.py \
  --model-file ./models/qwen.gguf \
  --output models/hf/qwen \
  --hf-model Qwen/Qwen-7B
```

Ollama 的 sha256 命名 blob 可直接作为 `--model-file`，包括裸 64 位十六进制
和 `sha256-<digest>` 两种文件名。无扩展名时按文件头识别格式：

- `GGUF` 魔数 → gguf
- 8 字节长度 + JSON 张量元数据 → safetensors
- zip（`PK\x03\x04`）或 pickle 协议 → bin

safetensors / bin blob 复制到输出目录时会写成 `model.safetensors` /
`pytorch_model.bin`，便于 HF 直接加载；多个文件按序号追加 `-1`、`-2`。

仅保存 tokenizer 和配置（不转权重）：

```bash
python scripts/ollama_to_hf.py \
  --ollama-model gemma3 \
  --output models/hf/gemma3 \
  --hf-model google/gemma-7b \
  --simple-conversion
```

## to-ollama：Hugging Face → GGUF → Ollama

从本地 HF 目录转换，产出 GGUF 与 Modelfile，但不注册到 Ollama：

```bash
python scripts/ollama_to_hf.py --to-ollama \
  --hf-dir models/hf/qwen \
  --ollama-model qwen-hf:latest \
  --outfile models/qwen-hf.gguf \
  --outtype f16 --no-create
```

从 HF 仓库转换并注册到 Ollama（`--remote` 让转换器远程读取权重）：

```bash
python scripts/ollama_to_hf.py --to-ollama \
  --hf-model Qwen/Qwen2.5-0.5B-Instruct --remote \
  --ollama-model qwen-hf:latest \
  --outfile models/qwen-hf.gguf \
  --system "You are a helpful assistant." \
  --parameter temperature=0.7 --parameter num_ctx=2048
```

`--system` / `--template` / `--parameter KEY=VALUE` 写入 Modelfile；
`--parameter` 可重复指定。文本不能含换行或三引号。

## 参数说明

| 参数 | 说明 |
|------|------|
| `--to-ollama` | 切到反向：HF → GGUF → Ollama |
| `--ollama-model` | to-hf 为来源模型名；to-ollama 为目标模型名 |
| `--model-file` | to-hf 直接指定模型文件（与 `--ollama-model` 互斥） |
| `--output` | to-hf 输出目录（该方向必需） |
| `--hf-model` | to-hf 用于加载 tokenizer；to-ollama 为来源 HF 仓库 |
| `--tokenizer` | to-hf 覆盖 tokenizer 名称 |
| `--format` | to-hf 指定模型格式，默认自动检测 |
| `--simple-conversion` | to-hf 仅保存 tokenizer 和配置 |
| `--full-conversion` | to-hf 完整转换（GGUF 默认启用） |
| `--hf-dir` | to-ollama 本地 HF 目录（需含 config.json） |
| `--remote` | to-ollama 远程读取 safetensors，配合 `--hf-model` |
| `--outfile` | to-ollama 输出 GGUF 路径（该方向必需） |
| `--outtype` | GGUF 张量类型，默认 auto |
| `--python` | 运行转换器的解释器（python / python3） |
| `--system` | Modelfile SYSTEM 文本 |
| `--template` | Modelfile TEMPLATE 文本 |
| `--parameter` | Modelfile PARAMETER，可重复 |
| `--no-create` | 只产出 GGUF 与 Modelfile，不调用 ollama create |
| `-v` | 显示详细日志 |

## 转换流程

to-hf 通过 Ollama 模型名：

1. 从 `~/.ollama/models/` 的 manifest 定位 blob（新格式
   `blobs/sha256/{digest[:2]}/{digest}`，旧格式 `blobs/sha256-{digest}`）
2. 按扩展名或文件头检测格式
3. GGUF 完整模式用 transformers loader 反量化、映射权重名并读出配置；
   写 `config.json` + `pytorch_model.bin`（无 safetensors 包时）
4. 简化模式只写配置与 tokenizer
5. safetensors / bin / pt 走权重复制路径

to-ollama：

1. 校验来源（HF 仓库名白名单或本地目录的 config.json）
2. 调用 vendored `convert_hf_to_gguf.py` 产出 GGUF
3. 在 GGUF 旁生成 Modelfile
4. 调用 `ollama create <name> -f <Modelfile>`（`--no-create` 时跳过）

## 注意事项

- 转换大模型耗时较长，需要足够磁盘空间；遵守模型许可证要求
- 首次使用会以稀疏浅克隆把 llama.cpp 的 `gguf-py`、`conversion` 和
  `convert_hf_to_gguf.py` 拉到 `.llama-tools/llama.cpp/`（约 5MB）
- 完整模式不支持的 GGUF 架构会明确报错，可改用 `--simple-conversion`

## 相关链接

- [llama.cpp](https://github.com/ggerganov/llama.cpp)
- [Ollama](https://ollama.ai)
- [Hugging Face Transformers](https://github.com/huggingface/transformers)
