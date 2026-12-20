---
title: Cyber 微调框架
---

基于 PEFT/LoRA 的聊天记录微调框架（把「我 / 对方」的聊天导出微调成一个会说话的模型）。

## 项目结构

> 与实际目录一一对应，供核对（`models/*` 与 `outputs` 被 `.gitignore` 忽略，克隆后需要自备权重）。

```text
cyber/
├── .env                          # 环境变量
├── corpus/                       # 数据目录
│   ├── dataset.py                # ConversationDataset，支持 raw / sharegpt / alpaca
│   ├── raw/chat.txt              # 原始聊天记录导出：每行「我: …」或「对方: …」（不入库）
│   └── processed/
│       ├── train.txt             # 训练集（不入库）
│       └── check.txt             # 验证集（不入库）
├── chat/                         # 原始聊天导出（txt/截图/PDF，不入库）
├── models/
│   ├── base_model/               # 基础模型（本地或 HF 下载）
│   └── hf/qwen/                  # 转换得到的 HF 权重/分词文件示例
├── params/
│   └── training_config.yaml      # 训练配置
├── scripts/                      # 脚本目录
│   ├── import_chat.py            # 第三方聊天导出（txt/csv/json）→ raw / ShareGPT
│   ├── prepare_data.py           # 原始文本 → ShareGPT
│   ├── llm_train.py              # 训练主脚本
│   ├── inference.py              # 交互式推理
│   ├── merge_lora.py             # LoRA 合并进基座 → 完整 HF 模型（入 Ollama 用）
│   ├── ollama_to_hf.py           # Ollama / GGUF ↔ Hugging Face 双向转换
│   └── utils/
│       ├── __init__.py
│       ├── data_utils.py         # clean_text / convert_raw_to_sharegpt
│       ├── ocr_utils.py          # 截图/PDF 文字抽取与角色判定（可选）
│       ├── vision_ocr.swift      # macOS Vision OCR 后端（首次使用时编译）
│       └── model_utils.py        # load_tokenizer / load_base_model / load_lora_model
├── training.sh                   # 一键流程：数据导入 → 训练 → 入 Ollama，infer 单独推理
├── test.py                       # 自测脚本（python test.py --help）
├── requirements.txt              # 依赖库
└── OLLAMA_TO_GUFF.md             # Ollama 模型转换详细指南
```

## 快速开始

### 一键执行

```bash
./training.sh            # 导入 → 训练 → 自动部署到 Ollama（条件见下）
./training.sh infer      # 训练完成后交互式推理
./training.sh ollama     # 只把结果部署到 Ollama
```

脚本分 `all` / `data` / `train` / `infer` / `ollama` 五个阶段，默认 `all`；`train` 和
`all` 在训练后会自动部署到 Ollama，条件是 `CYBER_OLLAMA` 不为 0、检测到
`ollama` 命令，且 `outputs/best_model/adapter_config.json` 存在。可用环境变量
覆盖默认值：`CYBER_PYTHON`（Python 路径）、
`CHAT_INPUT`（聊天导出目录）、`ME_NAME`（自己的昵称）、`CONFIG`（训练配置）、
`OLLAMA_MODEL`（默认 `qwen-lora:latest`）、`MERGED_DIR`、`GGUF_FILE`、`LORA_DIR`、
`MERGE_DEVICE`（`auto` 优先 CUDA，显存不足自动回退 CPU）。

### 1. 安装依赖

```bash
# torch / transformers / datasets / accelerate / peft / trl /
# bitsandbytes / tensorboard / ...
pip install -r requirements.txt
```

### 2. 准备数据

原始文件每行一句话，所属角色由前缀决定：

```text
我: 今天吃什么
对方: 随便
```

转换成 ShareGPT 格式（`--input` 与 `--output` **是必填参数**，少给会直接报 argparse 错误）：

```bash
python scripts/prepare_data.py \
  --input  corpus/raw/chat.txt \
  --output corpus/processed/train.txt \
  --self_name 我 --other_name 对方
```

产出文件是**每行一个 JSON 对象**（JSONL）。它虽然叫 `.txt`，但 `training_config.yaml`
里 `data_format: "sharegpt"`，加载时会按 JSON 逐行解析——**扩展名不代表纯文本**，别当纯文本打开另存。

同样的命令再生成一份 `corpus/processed/check.txt` 作为验证集（`data.val_path` 指向它）。

如果手上是微信 / QQ / 第三方工具导出的聊天记录（不是上面那种「我: …」格式），先用 `import_chat.py` 转成 raw：

```bash
python scripts/import_chat.py \
  --input ~/Downloads/xjy \
  --output corpus/raw/chat.txt \
  --me 我的昵称,我的备注 \
  --sharegpt
```

| 参数 | 说明 |
|------|------|
| `--input` | 聊天记录文件或目录（目录会递归收集 `.txt/.csv/.json/.jsonl` 等） |
| `--format` | `auto`（默认，自动识别）/ `plain` / `wechat` / `qq` / `csv` / `json` |
| `--me` | 只填自己的昵称或备注（多个用逗号分隔），**对方不用指定**；先按 role 取值识别，再按 `--me` 精确匹配，仍未匹配才归为对方；不填则依次按「昵称含『我』→ role 取值 → 首个发言者」推断 |
| `--output` | raw 输出路径，默认 `corpus/raw/chat.txt` |
| `--sharegpt` | 额外生成 ShareGPT 训练集/验证集（`--train-output`/`--val-output`/`--val-ratio` 可调） |
| `--ocr` | 同时导入截图与 PDF（详见下方「聊天截图 / PDF」） |
| `--ocr-engine` | `auto`（默认，优先 PaddleOCR）/ `paddle` / `vision` / `tesseract` |
| `--ocr-lang` | tesseract 语言包，默认 `chi_sim+eng`（PaddleOCR / Vision 下忽略） |
| `--exclude` | 跳过匹配的文件名，支持 `*` `?` 通配，可多次指定 |
| `--keep-noise` | 保留系统提示、撤回提示等噪声；`[图片]` 仍会被清洗掉 |
| `--dry-run` | 只解析并打印识别结果，不写文件 |

识别规则：带时间戳的行开启一条消息（后续行拼进同一条，适配多行消息），说话人末尾的 `(QQ号)` 会被去掉；同一人连续多条会合并成一条，`[图片]`/撤回提示等默认丢弃；空行作为会话分隔，每组 ShareGPT 对话都保证以「我」开口。

#### 聊天截图 / PDF（OCR）

微信、QQ 的长截图和「截图转 PDF」不能当文本读，加 `--ocr` 一起导入：

```bash
python scripts/import_chat.py --input chat/xjy --output corpus/raw/chat.txt --ocr --sharegpt
```

- 识别后端（`--ocr-engine`，auto 自动按可用顺序选）：
  - `paddle`：PaddleOCR，中文效果最好，跨平台。装 `pip install paddleocr paddlepaddle`，
    首次运行联网下载 PP-OCRv5 mobile 中文模型到 `~/.paddlex`。线程数默认
    `min(4, CPU 核心数)`，超过核心数会触发 Paddle BLAS 段错误，可用
    `CYBER_PADDLE_THREADS` 覆盖；实际速度随机器和图片变化，需自行测。
  - `vision`：macOS 系统 Vision，`xcode-select --install` 即可，首次编译约 15 秒并缓存到
    `~/.cache/cyber_ocr`。
  - `tesseract`：Linux/Windows 兜底，需装中文语言包：
    - macOS：`brew install tesseract tesseract-lang`
    - Debian/Ubuntu：`sudo apt install tesseract-ocr tesseract-ocr-chi-sim poppler-utils`
    - Arch：`pacman -S tesseract tesseract-data-chi_sim poppler`
    - Windows：装 tesseract 后把 `tesseract.exe` 加进 `PATH`，或设 `TESSDATA_PREFIX`

  tesseract 输出固定按 UTF-8 解码，`LANG=C` 的服务器上也不会乱码。
- 版式判定（每张截图独立判断）：
  - 普通气泡：先按绿色气泡判「我」，否则按对齐方向（**靠右 = 我，靠左 = 对方**）；顶部状态栏/联系人标题跳过，气泡折行并入上一条。
  - 合并转发 / 导出文本：若「昵称+冒号」单独成行的比例 ≥ 15%，改按
    `昵称：内容` 拆行，昵称再用 `--me` 映射成我/对方（大小写不敏感）。例如
    `--me SY,sy` 可同时匹配 OCR 把 `sy:` 识别成 `SY:` 的情况。微信深色主题的
    纯文本导出截图（黑底、无气泡、`玥:`/`sy:` 打头）也走这条路径；昵称行打头时
    不会把首条消息误当联系人标题切掉。
- PDF：优先直接抽取内嵌的原始位图（截图转 PDF 的常见形态，不丢分辨率，纯 Python 跨平台），不行再按 `pdftoppm` → `gs` → `sips`（仅 macOS）顺序整页渲染。
- OCR 结果按「缓存版本+引擎+绝对路径+文件大小+修改时间」缓存在
  `~/.cache/cyber_ocr/pages`，同一批图重复导入不会重跑识别，切换引擎或递增
  `CACHE_VERSION` 会重新识别。
- 无法形成双向对话的文件（单侧独白、纯照片）会被跳过；`--exclude '①*'` 之类的通配可手动排除某些文件。
- OCR 必然带噪声（个别错字、表情/卡片文字），导入后建议抽查 `corpus/raw/chat.txt`。

### 3. 准备模型

配置在 `params/training_config.yaml`：

| 字段 | 取值 | 说明 |
|------|--------|------|
| `model.local_model_path` | `models/base_model/qwen2.5-0.5b-instruct` | 非空时直接使用；路径错误会加载失败，不会自动回退 |
| `model.model_name` | `Qwen/Qwen2.5-0.5B-Instruct` | 仅在上一项留空时使用，可从 HF 下载 |
| `model.load_in_4bit` | `false` | 显存紧张时改为 `true` |
| `model.use_deepseek` | `false` | 配置保留，当前训练脚本尚未使用该开关 |

默认基座是 0.5B，适配 Jetson Orin 8GB 这类统一内存机器；显存更充裕时可换
`Qwen2.5-1.5B-Instruct`，并同步修改上面两个路径。下载走
`HF_ENDPOINT=https://hf-mirror.com`（脚本默认设置，可用同名环境变量覆盖）。

已有本地 Ollama 模型可以先转成 HF 格式：

```bash
python scripts/ollama_to_hf.py \
  --ollama-model deepseek-r1:8b \
  --output models/hf/deepseek \
  --hf-model deepseek-ai/DeepSeek-R1-Distill-Llama-8B
```

反向把 HF 模型转成 GGUF 与 Modelfile（示例不注册到 Ollama）：

```bash
python scripts/ollama_to_hf.py --to-ollama \
  --hf-dir models/hf/deepseek \
  --ollama-model deepseek-hf:latest \
  --outfile models/deepseek-hf.gguf --no-create
```

去掉示例里的 `--no-create` 才会调用 `ollama create` 注册模型。完整参数见
`OLLAMA_TO_GUFF.md`；to-hf 时把 `model.local_model_path` 指向转换结果。

### 4. 开始训练

```bash
./training.sh train
# 展开后等价于（$PY 默认上面那套虚拟环境，不可执行时回退 python3）：
PYTORCH_CUDA_ALLOC_CONF=expandable_segments:True \
  "$PY" scripts/llm_train.py --config params/training_config.yaml
# 多卡时由 launcher 传入 --local_rank <n>
```

关键训练参数（`params/training_config.yaml`）：

- **data**：`max_seq_length 256`、`num_workers 1`、`data_format sharegpt`、
  `human_role human` / `assistant_role gpt`
- **training**：`epochs 5`、`batch_size 2`、`val_batch_size 2`、
  `gradient_accumulation_steps 4`、`lr 2e-4`、`weight_decay 0.01`、
  `grad_clip 1.0`、`fp16 true`、`bf16 false`、`early_stop_patience 3`、
  `save_interval 1`、`out_dir outputs`
- **lora**：`r 16`、`lora_alpha 32`、`lora_dropout 0.05`，`target_modules` 为
  `q/k/v/o/gate/up/down_proj` 共 7 个
- **scheduler**：`warmup_steps 100`；实现固定用 linear，`type` 字段暂不生效
- **logging**：`log_dir outputs/logs`（TensorBoard）

### 5. 测试推理

```bash
./training.sh infer
# 展开后等价于：
"$PY" scripts/inference.py \
  --base_model models/base_model/qwen2.5-0.5b-instruct \
  --lora_path outputs/best_model \
  --max_new_tokens 64 --temperature 0.7
# 显存不足时加 --load_in_4bit
```

### 6. 部署到 Ollama

训练只保存 LoRA adapter（无 `config.json`），需先合并成完整 HF 模型才能转 GGUF。
`train` / `all` 训练后会自动执行以下步骤；也可手动 `./training.sh ollama`：

```bash
./training.sh ollama
# 展开后等价于：
"$PY" scripts/merge_lora.py --config params/training_config.yaml \
  --lora-dir outputs/best_model --output models/merged/qwen-lora --device auto
"$PY" scripts/ollama_to_hf.py --to-ollama \
  --hf-dir models/merged/qwen-lora --ollama-model qwen-lora:latest \
  --outfile models/qwen-lora.gguf --outtype f16
```

合并脚本优先用 CUDA（`--device auto`，显存不足自动回退 CPU），以 fp16 保持
与训练精度一致；默认 0.5B 基座合并产物约 1GB，换模型后大小会变。训练主循环
同样自动选 CUDA 并开启 `pin_memory`。未安装 `ollama`、`CYBER_OLLAMA=0` 或缺少
LoRA 产物时自动跳过。首次转换会联网克隆约 5MB 的 llama.cpp 转换脚本（已有则复用）。

## 自测

`test.py` 覆盖日志、命令白名单、Ollama 转换、聊天导入、OCR 与端到端全流程。
数据输入输出走临时目录，不会改动 `corpus/`；但会复用/写入 OCR 缓存、Paddle
模型缓存和 `scripts/.llama-tools/` 下的转换工具：

```bash
python test.py                  # 跑全部（依赖与缓存齐全时通常数秒，首次更久）
python test.py --list           # 只列测试清单
python test.py --only 全流程     # 只跑指定测试，名称支持子串匹配
python test.py --only 导入 OCR   # 多个关键字
```

| # | 测试 | 内容 |
|---|------|------|
| 1 | 日志设置 | logging 配置与 INFO/DEBUG 输出 |
| 2 | 命令执行 | `run_command` 白名单内命令执行与输出捕获 |
| 3 | 转换工具安装 | llama.cpp 转换工具是否就绪 |
| 4 | 模型目录搜索 | 按 ollama 模型名查找 manifest/文件 |
| 5 | 模型文件格式检测 | 识别 gguf / hf 模型文件格式 |
| 6 | 帮助命令 | `ollama_to_hf.py --help` 可用 |
| 7 | 反向转换帮助 | 全局 `--help` 输出包含 `--to-ollama` / `--outfile` |
| 8 | 反向转换校验 | HF → Ollama 名称与 Modelfile 文本校验 |
| 9 | blob 格式检测 | sha256 命名 blob 的 gguf/safetensors/bin 检测 |
| 10 | 聊天记录导入 | `import_chat.py` 导入 txt 并输出 raw |
| 11 | OCR 版式判定 | 气泡颜色/左右对齐 / 转发记录与导出文本昵称标签的角色判定 |
| 12 | 全流程 | 导入 → raw → ShareGPT → 数据集 → 配置 → OCR（截图 + PDF + 缓存） |
| 13 | OCR 后端 | PaddleOCR/Vision/tesseract 探测、引擎解析、PDF 位图抽取、首条消息保留 |
| 14 | PaddleOCR 后端 | 分块坐标映射、引擎缓存隔离 |
| 15 | LoRA 合并与 Ollama | `merge_lora.py` 帮助与基座解析、`CYBER_OLLAMA=0` 跳过 |

部分用例在依赖缺失时返回「跳过」：没有 ollama 模型跳过 4/5，没有 PaddleOCR
跳过 14，没有 tesseract 或 Pillow 跳过 13。转换工具安装失败、OCR 版式判定缺
Pillow 等仍计为失败。退出码 0 表示无失败用例，`--only` 无匹配时返回 1。

## 配置建议

- 本机用 `/home/jetson/.venvs/cyber` 的 Python；系统 Python 的 torch 不支持
  Jetson GPU。脚本默认走该环境，可用 `CYBER_PYTHON` 覆盖。
- 训练阶段脚本会设 `PYTORCH_CUDA_ALLOC_CONF=expandable_segments:True` 降低内存碎片。
- 显存不够就先降 `batch_size`，再考虑 `load_in_4bit: true`（BitsAndBytes 量化）。
- `bf16: true` 影响模型加载 dtype；训练 autocast 仍由 `fp16`/CUDA 控制，
  单独打开 `bf16` 不会启用 bf16 混合精度。
- `models/*`、`outputs`、`logs` 都被 `.gitignore` 忽略，仓库里只有配置与脚本；新环境要重新下载基座或执行第 3 步。

## 工程特色

- **模块化设计**：`corpus/dataset.py` 管数据，`scripts/utils/` 管文本清洗与模型加载，`scripts/` 只留流程脚本；`scripts/utils/` 采用懒加载，没装 torch 也能跑数据准备。
- **多格式支持**：`raw` / `sharegpt` / `alpaca` 三种 `data_format`，换语料不用改训练代码。
- **OCR 可选**：截图/PDF 走 PaddleOCR（首选，中文最好）、macOS Vision 或 tesseract，
  按版式推断角色，结果按引擎缓存复用；纯文本导入不依赖任何 OCR 组件。
- **集成 PEFT/LoRA**：7 个投影层做低秩微调，可量化加载；推理时内存中 `merge_and_unload`，入 Ollama 时由 `merge_lora.py` 导出完整模型。
- **早停与检查点**：`early_stop_patience: 3` + `save_interval: 1`，自动保留最佳权重。
- **可观测**：训练日志进 `outputs/logs`，支持 TensorBoard 与 tqdm 进度条。
- **Ollama 互通**：`ollama_to_hf.py` 双向转换——默认把 Ollama/GGUF 转成 HF
  格式再微调，`--to-ollama` 把 HF 模型转回 GGUF 并注册到 Ollama；`training.sh`
  训练后自动合并 LoRA 并注册到 Ollama。
- **端到端自测**：`test.py` 用临时目录串起导入 → ShareGPT → 数据集 → 配置 → OCR，依赖缺失自动跳过。

## 详细文档

- [Ollama 模型转换指南](OLLAMA_TO_GUFF.md)
