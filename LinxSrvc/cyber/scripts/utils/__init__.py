#!/usr/bin/env python3
# scripts/utils/__init__.py
"""工具函数包

model_utils 依赖 torch，这里按需懒加载——只做数据处理（如 prepare_data.py）时无需安装 torch。
"""
from .data_utils import clean_text, convert_raw_to_sharegpt

# 模型符号由下方 __getattr__ 懒加载，避免纯数据处理路径依赖 torch
# pylint: disable=undefined-all-variable
__all__ = [
    'load_tokenizer',
    'load_base_model',
    'load_lora_model',
    'clean_text',
    'convert_raw_to_sharegpt',
]

_MODEL_ATTRS = {'load_tokenizer', 'load_base_model', 'load_lora_model'}


def __getattr__(name):
    if name in _MODEL_ATTRS:
        from . import model_utils

        return getattr(model_utils, name)
    raise AttributeError(f"module {__name__!r} has no attribute {name!r}")
