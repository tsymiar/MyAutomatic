#!/usr/bin/env python3
# scripts/merge_lora.py
"""把训练产出的 LoRA 适配器合并进基座，导出完整 HF 模型目录。

训练脚本只保存 adapter（无 config.json），不能直接转 GGUF；本脚本产出
可被 ollama_to_hf.py --to-ollama 消费的完整模型。
"""
import argparse
import logging
import sys
from pathlib import Path

import torch
import yaml
from peft import PeftModel
from transformers import AutoModelForCausalLM, AutoTokenizer

CYBER_DIR = Path(__file__).resolve().parent.parent


def parse_args():
    parser = argparse.ArgumentParser(description="合并 LoRA 到完整 HF 模型")
    parser.add_argument("--config", default="params/training_config.yaml",
                        help="训练配置（用于读基座路径，相对 cyber 目录）")
    parser.add_argument("--lora-dir", default="outputs/best_model",
                        help="LoRA 适配器目录")
    parser.add_argument("--output", default="models/merged/qwen-lora",
                        help="合并后完整 HF 模型输出目录")
    parser.add_argument("--device", default="auto", choices=["auto", "cuda", "cpu"],
                        help="合并设备：auto（优先 CUDA）/cuda/cpu，默认 auto")
    return parser.parse_args()


def resolve(path: str) -> Path:
    p = Path(path)
    return p if p.is_absolute() else CYBER_DIR / p


def base_model_from_config(config_path: Path) -> str:
    with config_path.open(encoding="utf-8") as f:
        config = yaml.safe_load(f)
    model_cfg = config.get("model", {})
    return model_cfg.get("local_model_path") or model_cfg["model_name"]


def main() -> int:
    args = parse_args()
    logging.basicConfig(level=logging.INFO,
                        format="%(levelname)s: %(message)s")

    config_path = resolve(args.config)
    lora_dir = resolve(args.lora_dir)
    output = resolve(args.output)

    if not config_path.is_file():
        logging.error("训练配置不存在: %s", config_path)
        return 1
    if not (lora_dir / "adapter_config.json").is_file():
        logging.error("LoRA 目录缺少 adapter_config.json: %s", lora_dir)
        return 1

    base = base_model_from_config(config_path)
    base_path = Path(base)
    if not base_path.is_absolute() and (CYBER_DIR / base).is_dir():
        base = str(CYBER_DIR / base)

    logging.info("基座: %s", base)
    logging.info("LoRA: %s", lora_dir)
    logging.info("输出: %s", output)

    # 优先 GPU 合并；显存不足时回退 CPU，避免中断整个入 Ollama 流程
    device = args.device
    if device == "auto":
        device = "cuda" if torch.cuda.is_available() else "cpu"
    if device == "cuda" and not torch.cuda.is_available():
        logging.warning("CUDA 不可用，回退 CPU 合并")
        device = "cpu"
    # 与训练精度一致（配置 bf16: false），不擅自升精度
    dtype = torch.float16
    logging.info("合并设备: %s (%s)", device, dtype)

    def merge_on(target):
        base_model = AutoModelForCausalLM.from_pretrained(
            base, torch_dtype=dtype, trust_remote_code=True,
            low_cpu_mem_usage=True, device_map=target)
        merged = PeftModel.from_pretrained(base_model, str(lora_dir), device_map=target)
        return merged.merge_and_unload()

    try:
        model = merge_on(device)
    except torch.cuda.OutOfMemoryError:
        logging.warning("GPU 显存不足，回退 CPU 合并")
        torch.cuda.empty_cache()
        model = merge_on("cpu")
    model.eval()

    output.mkdir(parents=True, exist_ok=True)
    model.save_pretrained(output, safe_serialization=True)
    AutoTokenizer.from_pretrained(str(lora_dir), trust_remote_code=True).save_pretrained(output)
    logging.info("合并完成: %s", output)
    return 0


if __name__ == "__main__":
    sys.exit(main())
