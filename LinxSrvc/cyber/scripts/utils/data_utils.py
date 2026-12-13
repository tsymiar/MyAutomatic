# scripts/utils/data_utils.py
import re

def clean_text(text):
    """基础清洗：去除多余空格、表情符号等"""
    text = re.sub(r'\s+', ' ', text)
    text = re.sub(r'\[.*?\]', '', text)  # 去除表情符号标记
    return text.strip()

def convert_raw_to_sharegpt(raw_lines, self_name='我', other_name='对方'):
    """将简单的交替对话转换为ShareGPT格式

    空行视为会话分隔；每组对话必须从「我」开始（human 在前），
    对方单独开头的消息和会话末尾未配对的半轮会被丢弃。
    """
    conversations = []
    current_conv = []
    for line in raw_lines:
        if not line.strip():
            current_conv = []  # 会话边界，丢弃未配对的半轮
            continue
        if ':' not in line:
            continue
        speaker, content = line.split(':', 1)
        speaker = speaker.strip()
        content = clean_text(content)
        role = 'human' if speaker == self_name else 'gpt'
        if not current_conv and role == 'gpt':
            continue  # 从对方开口的会话，跳过这轮
        current_conv.append({"from": role, "value": content})
        # 假设每两轮为一个完整对话，可根据实际调整
        if len(current_conv) >= 2:
            conversations.append({"conversations": current_conv})
            current_conv = []
    return conversations
