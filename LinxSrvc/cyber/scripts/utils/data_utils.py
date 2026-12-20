# scripts/utils/data_utils.py
import re

def clean_text(text):
    text = re.sub(r'\s+', ' ', text)
    text = re.sub(r'\[.*?\]', '', text)
    return text.strip()

def convert_raw_to_sharegpt(raw_lines, self_name='我', other_name='对方'):
    """按空行分段，将「我」开头的交替对话转为 ShareGPT，丢弃未配对的半轮"""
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
        # 每两条消息组成一轮完整对话
        if len(current_conv) >= 2:
            conversations.append({"conversations": current_conv})
            current_conv = []
    return conversations
