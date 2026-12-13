#!/usr/bin/env bash
# 聊天记录 → ShareGPT → LoRA 训练的一键流程
set -euo pipefail

cd "$(dirname "$0")"

PY="${CYBER_PYTHON:-/home/jetson/.venvs/cyber/bin/python}"
if [ ! -x "$PY" ]; then
    PY=python3
fi

CHAT_INPUT="${CHAT_INPUT:-chat/xjy}"
ME_NAME="${ME_NAME:-听º﹋碎、雨}"
CONFIG="${CONFIG:-params/training_config.yaml}"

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

case "${1:-all}" in
    data)
        run_data
        ;;
    train)
        run_train
        ;;
    infer)
        run_infer
        ;;
    all)
        run_data
        run_train
        echo "训练完成；运行 '$0 infer' 开始推理。"
        ;;
    *)
        echo "用法: $0 {all|data|train|infer}" >&2
        exit 1
        ;;
esac
