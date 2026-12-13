---
title: Cyber 微调框架
---

基于 PEFT/LoRA 的聊天记录微调框架（把「我 / 对方」的聊天导出微调成一个会说话的模型）。

## 项目结构

> 与实际目录一一对应，供核对（`models/*` 与 `outputs` 被 `.gitignore` 忽略，克隆后需要自备权重）。

```text
cyber/
├── .env                          # 环境变量（当前为空文件）
├── .gitmodules                   # 子模块：.llama-tools/llama.cpp-to-hf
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
│   ├── ollama_to_hf.py           # Ollama ↔ Hugging Face 格式互转
│   └── utils/
│       ├── __init__.py
│       ├── data_utils.py         # clean_text / convert_raw_to_sharegpt
│       ├── ocr_utils.py          # 截图/PDF 文字抽取与角色判定（可选）
│       ├── vision_ocr.swift      # macOS Vision OCR 后端（首次使用时编译）
│       └── model_utils.py        # load_tokenizer / load_base_model / load_lora_model
├── training.sh                   # 一键流程：数据导入 → 训练，infer 阶段单独推理
├── test.py                       # 自测脚本（python test.py --help）
├── requirements.txt              # 依赖库
└── OLLAMA_TO_GUFF.md             # Ollama 模型转换详细指南
```

## 快速开始

### 一键执行

```bash
./training.sh            # 导入聊天记录 → 训练（默认基座 0.5B）
./training.sh infer      # 训练完成后交互式推理
```

脚本分 `all` / `data` / `train` / `infer` 四个阶段，默认 `all`。可用环境变量覆盖
默认值：`CYBER_PYTHON`（Python 路径）、`CHAT_INPUT`（聊天导出目录）、
`ME_NAME`（自己的昵称）、`CONFIG`（训练配置）。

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
| `--me` | 只填自己的昵称或备注（多个用逗号分隔），**对方不用指定**，未匹配到的一律算对方；不填则依次按「昵称含『我』→ role 取值 → 首个发言者」推断 |
| `--output` | raw 输出路径，默认 `corpus/raw/chat.txt` |
| `--sharegpt` | 额外生成 ShareGPT 训练集/验证集（`--train-output`/`--val-output`/`--val-ratio` 可调） |
| `--ocr` | 同时导入截图与 PDF（详见下方「聊天截图 / PDF」） |
| `--ocr-lang` | tesseract 语言包，默认 `chi_sim+eng`（macOS Vision 下忽略） |
| `--exclude` | 跳过匹配的文件名，支持 `*` `?` 通配，可多次指定 |
| `--keep-noise` | 保留 `[图片]`、撤回提示等噪声 |
| `--dry-run` | 只解析并打印识别结果，不写文件 |

识别规则：带时间戳的行开启一条消息（后续行拼进同一条，适配多行消息），说话人末尾的 `(QQ号)` 会被去掉；同一人连续多条会合并成一条，`[图片]`/撤回提示等默认丢弃；空行作为会话分隔，每组 ShareGPT 对话都保证以「我」开口。

#### 聊天截图 / PDF（OCR）

微信、QQ 的长截图和「截图转 PDF」不能当文本读，加 `--ocr` 一起导入：

```bash
python scripts/import_chat.py --input chat/xjy --output corpus/raw/chat.txt --ocr --sharegpt
```

- 识别后端：macOS 优先用系统 Vision（`xcode-select --install` 即可，中文效果好）；Linux/Windows 用 `tesseract`，需装中文语言包：
  - macOS：`brew install tesseract tesseract-lang`
  - Debian/Ubuntu：`sudo apt install tesseract-ocr tesseract-ocr-chi-sim poppler-utils`
  - Arch：`pacman -S tesseract tesseract-data-chi_sim poppler`
  - Windows：装 tesseract 后把 `tesseract.exe` 加进 `PATH`，或设 `TESSDATA_PREFIX`

  Vision 程序首次运行会编译约 15 秒并缓存在 `~/.cache/cyber_ocr`；tesseract 输出固定按 UTF-8 解码，`LANG=C` 的服务器上也不会乱码。
- 版式判定（每张截图独立判断）：
  - 普通气泡：按对齐方向推断，**靠右 = 我，靠左 = 对方**；顶部状态栏/联系人标题跳过，气泡折行并入上一条。
  - 合并转发记录：若「昵称+冒号」单独成行的比例 ≥ 15%，改按 `昵称：内容` 拆行，昵称再用 `--me` 映射成我/对方（大小写不敏感）。例如 `--me SY,sy`。
- PDF：优先直接抽取内嵌的原始位图（截图转 PDF 的常见形态，不丢分辨率，纯 Python 跨平台），不行再按 `pdftoppm` → `gs` → `sips`（仅 macOS）顺序整页渲染。
- OCR 结果按「路径+大小+修改时间」缓存在 `~/.cache/cyber_ocr/pages`，同一批图重复导入不会重跑识别。
- 无法形成双向对话的文件（单侧独白、纯照片）会被跳过；`--exclude '①*'` 之类的通配可手动排除某些文件。
- OCR 必然带噪声（个别错字、表情/卡片文字），导入后建议抽查 `corpus/raw/chat.txt`。

### 3. 准备模型

配置在 `params/training_config.yaml`：

| 字段 | 取值 | 说明 |
|------|--------|------|
| `model.local_model_path` | `models/base_model/qwen2.5-0.5b-instruct` | 存在时优先 |
| `model.model_name` | `Qwen/Qwen2.5-0.5B-Instruct` | 缺失时从 HF 下载 |
| `model.load_in_4bit` | `false` | 显存紧张时改为 `true` |
| `model.use_deepseek` | `false` | 需要 DeepSeek 官方实现时开启 |

默认基座是 0.5B，适配 Jetson Orin 8GB 这类统一内存机器；显存更充裕时可换
`Qwen2.5-1.5B-Instruct`，并同步修改上面两个路径。下载走
`HF_ENDPOINT=https://hf-mirror.com`（脚本默认设置，可用同名环境变量覆盖）。

已有本地 Ollama 模型可以先转成 HF 格式：

```bash
python scripts/ollama_to_hf.py \
  --ollama-model deepseek-r1:8b \
  --output models/hf/deepseek \
  --hf-model deepseek-ai/DeepSeek-R1-Distill-Llama-8B

cat OLLAMA_TO_GUFF.md      # 完整参数说明
```

然后把 `model.local_model_path` 指向转换结果。

### 4. 开始训练

```bash
./training.sh train
# 展开后等价于：
PYTORCH_CUDA_ALLOC_CONF=expandable_segments:True \
  /home/jetson/.venvs/cyber/bin/python scripts/llm_train.py \
  --config params/training_config.yaml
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
- **scheduler**：`type linear`、`warmup_steps 100`
- **logging**：`log_dir outputs/logs`（TensorBoard）

### 5. 测试推理

```bash
./training.sh infer
# 展开后等价于：
python scripts/inference.py \
  --base_model models/base_model/qwen2.5-0.5b-instruct \
  --lora_path outputs/best_model \
  --max_new_tokens 64 --temperature 0.7
# 显存不足时加 --load_in_4bit
```

## 自测

`test.py` 覆盖日志、命令白名单、Ollama 转换、聊天导入、OCR 与端到端全流程，全程在临时目录里跑，不会改动 `corpus/`：

```bash
python test.py                  # 跑全部（约 5 秒）
python test.py --list           # 只列测试清单
python test.py --only 全流程     # 只跑指定测试，名称支持子串匹配
python test.py --only 导入 OCR   # 多个关键字
```

| # | 测试 | 内容 |
|---|------|------|
| 1 | 日志设置 | logging 配置与 INFO/DEBUG 输出 |
| 2 | 命令执行 | `run_command` 白名单内命令执行与输出捕获 |
| 3 | 转换工具安装 | llama.cpp-to-hf 转换工具是否就绪 |
| 4 | 模型目录搜索 | 按 ollama 模型名查找 manifest/文件 |
| 5 | 模型文件格式检测 | 识别 gguf / hf 模型文件格式 |
| 6 | 帮助命令 | `ollama_to_hf.py --help` 可用 |
| 7 | 聊天记录导入 | `import_chat.py` 导入 txt 并输出 raw |
| 8 | OCR 版式判定 | 气泡左右对齐 / 转发记录昵称标签的角色判定 |
| 9 | 全流程 | 导入 → raw → ShareGPT → 数据集 → 配置 → OCR（截图 + PDF + 缓存） |
| 10 | OCR 后端 | Vision/tesseract 探测、模拟非 macOS 走 tesseract、PDF 位图抽取 |

依赖缺失按「跳过」处理，不算失败：没有 ollama 模型跳过 4/5，没有 tesseract 跳过 10，没装 Pillow 时 9 的 OCR 步骤自动略过。退出码 0 表示无失败用例，`--only` 无匹配时返回 1。

## 配置建议

- 本机用 `/home/jetson/.venvs/cyber` 的 Python；系统 Python 的 torch 不支持
  Jetson GPU。脚本默认走该环境，可用 `CYBER_PYTHON` 覆盖。
- 训练阶段脚本会设 `PYTORCH_CUDA_ALLOC_CONF=expandable_segments:True` 降低内存碎片。
- 显存不够就先降 `batch_size`，再考虑 `load_in_4bit: true`（BitsAndBytes 量化）。
- 显卡支持 bfloat16 时可设 `bf16: true`；与 `fp16` 不必同时开。
- `models/*`、`outputs`、`logs` 都被 `.gitignore` 忽略，仓库里只有配置与脚本；新环境要重新下载基座或执行第 3 步。

## 工程特色

- **模块化设计**：`corpus/dataset.py` 管数据，`scripts/utils/` 管文本清洗与模型加载，`scripts/` 只留流程脚本；`scripts/utils/` 采用懒加载，没装 torch 也能跑数据准备。
- **多格式支持**：`raw` / `sharegpt` / `alpaca` 三种 `data_format`，换语料不用改训练代码。
- **OCR 可选**：截图/PDF 走 macOS Vision 或 tesseract，按版式推断角色，结果缓存复用；纯文本导入不依赖任何 OCR 组件。
- **集成 PEFT/LoRA**：7 个投影层做低秩微调，可量化加载，训完 `merge_and_unload` 合成完整模型。
- **早停与检查点**：`early_stop_patience: 3` + `save_interval: 1`，自动保留最佳权重。
- **可观测**：训练日志进 `outputs/logs`，支持 TensorBoard 与 tqdm 进度条。
- **Ollama 互通**：`ollama_to_hf.py` 支持把本地 Ollama 模型转成 HF 格式再微调。
- **端到端自测**：`test.py` 用临时目录串起导入 → ShareGPT → 数据集 → 配置 → OCR，依赖缺失自动跳过。

## 详细文档

- [Ollama 模型转换指南](OLLAMA_TO_GUFF.md)
