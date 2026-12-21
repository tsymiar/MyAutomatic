#!/usr/bin/env bash
# 聊天记录 → ShareGPT → LoRA 训练的一键流程
set -euo pipefail

cd "$(dirname "$0")"

PY="${CYBER_PYTHON:-/home/jetson/.venvs/cyber/bin/python}"
if [ ! -x "$PY" ]; then
    PY=python3
fi

CHAT_INPUT="${CHAT_INPUT:-chat/xjy}"
ME_NAME="${ME_NAME:-sy,听}"  # 导入聊天记录时的昵称，默认 sy,听
CONFIG="${CONFIG:-params/training_config.yaml}"

# 训练后自动部署到 Ollama（仅当检测到 ollama 命令且 CYBER_OLLAMA 不为 0）
CYBER_OLLAMA="${CYBER_OLLAMA:-1}"
OLLAMA_MODEL="${OLLAMA_MODEL:-qwen-lora:latest}"
MERGED_DIR="${MERGED_DIR:-models/merged/qwen-lora}"
GGUF_FILE="${GGUF_FILE:-models/qwen-lora.gguf}"
LORA_DIR="${LORA_DIR:-outputs/best_model}"
MERGE_DEVICE="${MERGE_DEVICE:-auto}"  # auto 优先 CUDA，显存不足自动回退 CPU

# 阶段标题集中定义，调用处只引用变量
readonly TITLE_DATA='导入聊天记录'
readonly TITLE_TRAIN='LoRA 微调'
readonly TITLE_INFER='交互式推理'
readonly TITLE_OLLAMA='部署到 Ollama'

# 阶段化打印：每个阶段起止都可见并计时，避免长任务"静默跑"不友好
run_stage() {
    local title="$1"
    shift
    printf '\n===== %s =====\n' "$title"
    local start=$SECONDS
    "$@"
    printf '===== %s 完成（%ds）=====\n' "$title" "$((SECONDS - start))"
}

show_banner() {
    local stage="${1:-all}"
    printf '聊天记录 → LoRA 微调 → Ollama 一键流程\n'
    printf '  阶段:     %s\n' "$stage"
    printf '  Python:   %s\n' "$PY"
    printf '  聊天输入: %s\n' "$CHAT_INPUT"
    printf '  训练配置: %s\n' "$CONFIG"
    printf '  我的昵称: %s\n' "$ME_NAME"
    printf '  Ollama:   %s\n' "$(
        if [ "$CYBER_OLLAMA" = "0" ]; then echo '关闭（CYBER_OLLAMA=0）'
        else echo "$OLLAMA_MODEL（合并设备 $MERGE_DEVICE）"; fi)"
}

run_data() {
    "$PY" scripts/import_chat.py \
        --input "$CHAT_INPUT" \
        --output corpus/raw/chat.txt \
        --me "$ME_NAME" \
        --ocr --sharegpt
}

run_train() {
    export PYTORCH_CUDA_ALLOC_CONF="${PYTORCH_CUDA_ALLOC_CONF:-expandable_segments:True}"
    export HF_ENDPOINT="${HF_ENDPOINT:-https://hf-mirror.com}"
    "$PY" scripts/llm_train.py --config "$CONFIG"
}

run_infer() {
    "$PY" scripts/inference.py \
        --base_model models/base_model/qwen2.5-0.5b-instruct \
        --lora_path outputs/best_model \
        --max_new_tokens 64 --temperature 0.7
}

run_ollama() {
    if [ "$CYBER_OLLAMA" = "0" ]; then
        echo "CYBER_OLLAMA=0，跳过部署到 Ollama。"
        return 0
    fi
    if ! command -v ollama >/dev/null 2>&1; then
        echo "未检测到 ollama，跳过模型加载。"
        return 0
    fi
    if [ ! -f "$LORA_DIR/adapter_config.json" ]; then
        echo "⚠ 未找到 $LORA_DIR，跳过部署到 Ollama。"
        return 0
    fi

    echo "合并 LoRA 到完整模型: $MERGED_DIR"
    "$PY" scripts/merge_lora.py \
        --config "$CONFIG" \
        --lora-dir "$LORA_DIR" \
        --output "$MERGED_DIR" \
        --device "$MERGE_DEVICE"

    echo "转换并注册到 Ollama: $OLLAMA_MODEL"
    "$PY" scripts/ollama_to_hf.py --to-ollama \
        --hf-dir "$MERGED_DIR" \
        --ollama-model "$OLLAMA_MODEL" \
        --outfile "$GGUF_FILE" \
        --outtype f16
    echo "✓ 已部署到 Ollama: $OLLAMA_MODEL"
}

STAGE="${1:-all}"
case "$STAGE" in
    all|data|train|infer|ollama) ;;
    *)
        echo "脚本用法: $0 {all|data|train|infer|ollama}" >&2
        exit 1
        ;;
esac
show_banner "$STAGE"
case "$STAGE" in
    data)
        run_stage "$TITLE_DATA" run_data
        ;;
    train)
        run_stage "$TITLE_TRAIN" run_train
        run_stage "$TITLE_OLLAMA" run_ollama
        ;;
    infer)
        run_stage "$TITLE_INFER" run_infer
        ;;
    ollama)
        run_stage "$TITLE_OLLAMA" run_ollama
        ;;
    all)
        run_stage "$TITLE_DATA" run_data
        run_stage "$TITLE_TRAIN" run_train
        run_stage "$TITLE_OLLAMA" run_ollama
        echo "训练完成；运行 '$0 infer' 开始推理。"
        ;;
    *)
        echo "脚本用法: $0 {all|data|train|infer|ollama}" >&2
        exit 1
        ;;
esac
